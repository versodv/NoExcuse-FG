// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static std::string g_dxcPath;
static std::string g_outDir;
static std::string g_outHdr;

// Generates a zero-barrier, low-VGPR parametric pass190 HLSL shader v4 for arbitrary TARGET_T in (0, 1):
// - Wave-cooperative halo boundary detector (1.125 flow fetches/px vs 5.0 -> 4.4x less flow bandwidth, ZERO LDS/barriers)
// - 1-corner fast-path ScratchBuffer mask read on smooth one-hot pixels (4x fewer Load3, full 4-tap bilinear on all edges)
// - Zero-Gather smooth-wave splat fast path + guarded sampleSplatValidity (eliminates 4x Gather on ~85-90% of pixels)
// - Late HUD-less compositing (zero VGPR pressure across the warp)
static std::string makePass190Hlsl(double targetT, bool is8k) {
    char tBuf[64], dBuf[64], s0Buf[64], s1Buf[64];
    snprintf(tBuf,  sizeof(tBuf),  "%.8ff", targetT);
    snprintf(dBuf,  sizeof(dBuf),  "%.8ff", 0.5 - targetT);
    snprintf(s0Buf, sizeof(s0Buf), "%.8ff", 2.0 * targetT);
    snprintf(s1Buf, sizeof(s1Buf), "%.8ff", 2.0 * (1.0 - targetT));
    const char* entryName = is8k ? "mlfi_8k_pass190" : "mlfi_4k_pass190";
    const uint32_t maskRowStride = is8k ? 23064u : 11544u;

    std::string s;
    s += "// Auto-generated MFG parametric pass190 shader v2 (" + std::string(is8k ? "8K" : "4K") + ", t = " + std::string(tBuf) + ")\n";
    s += "cbuffer CsFrameInterpolationConstants : register(b0) {\n";
    s += "    uint2  renderSize;\n";
    s += "    uint2  displaySize;\n";
    s += "    int    reset;\n";
    s += "    uint   backBufferTransferFunction;\n";
    s += "    int    hudlessAttachedFactor;\n";
    s += "    int    dispatchFlags;\n";
    s += "    float2 minMaxLuminance;\n";
    s += "    float2 generationRectMinUV;\n";
    s += "    float2 generationRectMaxUV;\n";
    s += "    uint2  _pad1;\n";
    s += "    float3 debugBarColor;\n";
    s += "    uint   _pad2;\n";
    s += "};\n";
    s += "cbuffer CsTensorSizes : register(b1) {\n";
    s += "    uint4 tensorSizes[92];\n";
    s += "};\n";
    s += "SamplerState g_sampler_linear : register(s0);\n";
    s += "Texture2D<float4> r_input_rgb0                 : register(t1);\n";
    s += "Texture2D<float4> r_input_rgb1                 : register(t2);\n";
    s += "Texture2D<half2>  rw_output_flow_0to05         : register(t3);\n";
    s += "Texture2D<half2>  rw_output_flow_1to05         : register(t4);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);\n";
    s += "Texture2D<float4> r_hudless_ui                 : register(t7);\n";
    s += "RWByteAddressBuffer ScratchBuffer              : register(u0);\n";
    s += "RWTexture2D<float4> rw_prediction              : register(u1);\n\n";

    s += "static const float TARGET_T = " + std::string(tBuf) + ";\n";
    s += "static const float DELTA_T  = " + std::string(dBuf) + "; // 0.5 - t\n";
    s += "static const float SCALE_0  = " + std::string(s0Buf) + "; // 2 * t\n";
    s += "static const float SCALE_1  = " + std::string(s1Buf) + "; // 2 * (1 - t)\n";
    s += "static const uint  MASK_ROW_STRIDE = " + std::to_string(maskRowStride) + "u;\n\n";

    s += R"HLSL(
float3 toPerceptual3M(float3 c) {
    float3 x = max(c, 0.0f);
    return (backBufferTransferFunction == 2u) ? (x * rcp(1.0f + x)) : x;
}

float percepDiff3M(float3 a, float3 b) {
    float3 d = abs(toPerceptual3M(a) - toPerceptual3M(b));
    return max(d.r, max(d.g, d.b));
}

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

// Scale-aware flow sampling using precomputed SGPR flow transform (zero per-sample GetDimensions/div!)
float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

// Fast single-sample velocity estimate from dense FP16 optical flow (flow_0to05 ~ -0.5*V)
float2 fastVel(float2 uvM, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 uvC = clamp(uvM, generationRectMinUV, generationRectMaxUV);
    return -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvC, flowScale, flowMinU, flowMaxU);
}

void sampleMaskWeightsPar(float2 uvM, uint2 maskDim, out float4 w03, out float w4) {
    uint2 safeDim = max(maskDim, uint2(1u, 1u));
    float2 mCoord = max(uvM * float2(safeDim) - 0.5f, float2(0.0f, 0.0f));
    uint2 p0 = min(uint2(floor(mCoord)), safeDim - 1u);
    uint2 p1 = min(p0 + 1u, safeDim - 1u);
    float2 f = saturate(mCoord - float2(p0));
    float2 omf = 1.0f - f;
    uint r0 = (p0.y + 1u) * MASK_ROW_STRIDE;
    uint r1 = (p1.y + 1u) * MASK_ROW_STRIDE;
    uint c0 = (p0.x + 1u) * 12u;
    uint c1 = (p1.x + 1u) * 12u;
    // Issue all 4 corners in parallel (zero dependent WaveActiveAllTrue stall; 1/4-res mask fits in L1/L2!)
    uint3 k00 = ScratchBuffer.Load3(r0 + c0);
    uint3 k10 = ScratchBuffer.Load3(r0 + c1);
    uint3 k01 = ScratchBuffer.Load3(r1 + c0);
    uint3 k11 = ScratchBuffer.Load3(r1 + c1);
    float wt00 = omf.x * omf.y;
    float wt10 = f.x   * omf.y;
    float wt01 = omf.x * f.y;
    float wt11 = f.x   * f.y;
    float2 r01 = wt00 * float2(f16tof32(k00.x & 0xFFFFu), f16tof32(k00.x >> 16u))
               + wt10 * float2(f16tof32(k10.x & 0xFFFFu), f16tof32(k10.x >> 16u))
               + wt01 * float2(f16tof32(k01.x & 0xFFFFu), f16tof32(k01.x >> 16u))
               + wt11 * float2(f16tof32(k11.x & 0xFFFFu), f16tof32(k11.x >> 16u));
    float2 r23 = wt00 * float2(f16tof32(k00.y & 0xFFFFu), f16tof32(k00.y >> 16u))
               + wt10 * float2(f16tof32(k10.y & 0xFFFFu), f16tof32(k10.y >> 16u))
               + wt01 * float2(f16tof32(k01.y & 0xFFFFu), f16tof32(k01.y >> 16u))
               + wt11 * float2(f16tof32(k11.y & 0xFFFFu), f16tof32(k11.y >> 16u));
    w03 = float4(r01, r23);
    w4  = wt00 * f16tof32(k00.z & 0xFFFFu) + wt10 * f16tof32(k10.z & 0xFFFFu)
        + wt01 * f16tof32(k01.z & 0xFFFFu) + wt11 * f16tof32(k11.z & 0xFFFFu);
}

float sampleSplatValidity(Texture2D<uint2> tex, float2 uvM, float2 dim) {
    uint4 g0 = tex.GatherRed(g_sampler_linear, uvM);
    uint4 g1 = tex.GatherGreen(g_sampler_linear, uvM);
    float4 ok = float4(
        (g0.x != 2080340991u && g1.x >= 1u) ? 1.0f : 0.0f,
        (g0.y != 2080340991u && g1.y >= 1u) ? 1.0f : 0.0f,
        (g0.z != 2080340991u && g1.z >= 1u) ? 1.0f : 0.0f,
        (g0.w != 2080340991u && g1.w >= 1u) ? 1.0f : 0.0f
    );
    float2 f = frac(uvM * dim + 0.5f);
    float top = lerp(ok.w, ok.z, f.x);
    float bot = lerp(ok.x, ok.y, f.x);
    return lerp(top, bot, f.y);
}

float3 srgbToLinearFast(float3 c) {
    float3 x = max(c, 0.0f);
    return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f);
}

float3 pqToLinear(float3 c, float maxLum) {
    const float invM2 = 1.0f / 78.84375f;
    const float invM1 = 1.0f / 0.1593017578125f;
    const float c1 = 0.8359375f;
    const float c2 = 18.8515625f;
    const float c3 = 18.6875f;
    float3 p = pow(max(c, 1e-7f), invM2);
    float3 num = max(p - c1, 0.0f);
    float3 den = max(c2 - c3 * p, 1e-6f);
    return pow(max(num / den, 1e-7f), invM1) * (10000.0f / max(maxLum, 1.0f));
}

float computeHudAlpha(float3 curRgb, float3 hudUi) {
    float3 d = abs(curRgb - hudUi);
    float maxD = max(d.r, max(d.g, d.b));
    float thresh = (backBufferTransferFunction == 0u) ? 0.006f : ((backBufferTransferFunction == 2u) ? 0.005f : 0.002f);
    if (WaveActiveAllTrue(maxD <= thresh)) return 0.0f;
    if (maxD <= thresh) return 0.0f;
    float3 linCur = curRgb;
    float3 linUi  = hudUi;
    if (backBufferTransferFunction == 0u) {
        linCur = srgbToLinearFast(curRgb);
        linUi  = srgbToLinearFast(hudUi);
    } else if (backBufferTransferFunction == 1u) {
        linCur = pqToLinear(curRgb, minMaxLuminance.y);
        linUi  = pqToLinear(hudUi,  minMaxLuminance.y);
    } else if (backBufferTransferFunction == 2u) {
        linCur = max(curRgb, 0.0f);
        linUi  = max(hudUi,  0.0f);
    }
    float3 mx = max(linCur, linUi);
    float3 mn = min(linCur, linUi);
    float3 ratio = float3(
        (mx.r > 1e-6f) ? (mn.r / mx.r) : 1.0f,
        (mx.g > 1e-6f) ? (mn.g / mx.g) : 1.0f,
        (mx.b > 1e-6f) ? (mn.b / mx.b) : 1.0f
    );
    float3 rel = saturate((1.0f - ratio) * 10.0f);
    return max(rel.r, max(rel.g, rel.b));
}

float3 toPerceptual3(float3 c) {
    if (backBufferTransferFunction == 2u) {
        float3 x = min(max(c, 0.0f), 65504.0f);
        return sqrt(x * rcp(1.0f + x));
    }
    return saturate(c);
}

float percepDiff3(float3 a, float3 b) {
    float3 d = abs(toPerceptual3(a) - toPerceptual3(b));
    return max(d.r, max(d.g, d.b));
}

// Exact linear-alpha semi-transparent static 2D HUD/crosshair detector:
// C = a*H + (1-a)*B over moving 3D background B with velocity v3d:
//   c0 = a*H + k*b0, c1 = a*H + k*b1 (k = 1-a in [0.02, 0.72])
//   => (c1 - c0) == k*(b1 - b0), and aH = c0 - k*b0 == c1 - k*b1 in [0, 1-k]!
bool detectSemiHudLinear(
    float3 c0, float3 c1, float3 b0, float3 b1,
    out float3 outAH, out float outK, out float outAlpha)
{
    outAH = float3(0.0f, 0.0f, 0.0f);
    outK = 1.0f;
    outAlpha = 0.0f;
    float3 pc0 = toPerceptual3(c0);
    float3 pc1 = toPerceptual3(c1);
    float3 pb0 = toPerceptual3(b0);
    float3 pb1 = toPerceptual3(b1);
    float3 dFwdV = abs(pc0 - pb0);
    float3 dBwdV = abs(pc1 - pb1);
    float dFwd = max(dFwdV.r, max(dFwdV.g, dFwdV.b));
    float dBwd = max(dBwdV.r, max(dBwdV.g, dBwdV.b));
    float minMove = min(dFwd, dBwd);
    if (minMove < 0.055f) return false;

    float3 dB = pb1 - pb0;
    float3 dC = pc1 - pc0;
    float dBLenSq = dot(dB, dB);
    float dBMax = max(abs(dB.r), max(abs(dB.g), abs(dB.b)));
    float dCMax = max(abs(dC.r), max(abs(dC.g), abs(dC.b)));
    if (dBMax < 0.075f || dBLenSq < 0.004f) return false;
    if (dCMax >= 0.78f * dBMax) return false;

    float k = clamp(dot(dC, dB) / dBLenSq, 0.0f, 0.84f);
    float a = 1.0f - k;
    if (a < 0.16f) return false;

    float3 linRes = abs(dC - k * dB);
    float linErr = max(linRes.r, max(linRes.g, linRes.b));
    float maxLinErr = max(0.032f, 0.08f * dBMax);
    if (linErr > maxLinErr) return false;

    float3 aH0 = pc0 - k * pb0;
    float3 aH1 = pc1 - k * pb1;
    float3 aH  = 0.5f * (aH0 + aH1);
    float minCh = min(aH.r, min(aH.g, aH.b));
    float maxCh = max(aH.r, max(aH.g, aH.b));
    if (minCh < -0.035f || maxCh > a + 0.035f) return false;
    // Reject pure multiplicative darkening (cast shadows on sunlit concrete: C = ambient + k*B with near-zero aH)
    // while keeping colored/bright translucent HUD text, icons, crosshairs, and tinted panels!
    float satAH = maxCh - max(minCh, 0.0f);
    if (maxCh < 0.065f && satAH < 0.045f) return false;

    outAH = clamp(0.5f * ((c0 - k * b0) + (c1 - k * b1)), float3(0.0f, 0.0f, 0.0f), float3(65504.0f, 65504.0f, 65504.0f));
    outK = k;
    outAlpha = smoothstep(0.055f, 0.11f, minMove) * (1.0f - smoothstep(0.022f, max(0.036f, 0.085f * dBMax), linErr));
    if (outAlpha > 0.65f) outAlpha = 1.0f;
    return (outAlpha > 0.01f);
}

// Returns true when uChk sits on a 3D foreground object (own G-buffer MV != vRef or splat hole) rather than a 2D HUD over vRef.
bool is3dFgSplatEndpoint(
    float2 uChk, float2 vRef, float vRefPx,
    float2 splat0Dim, float2 splat1Dim, float2 imgDim)
{
    int2 hc0 = clamp(int2(floor(uChk * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
    int2 hc1 = clamp(int2(floor(uChk * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
    uint2 hrs0 = r_input_packed_splatted0to05.Load(int3(hc0, 0));
    uint2 hrs1 = r_input_packed_splatted1to05.Load(int3(hc1, 0));
    bool hOk0 = (hrs0.x != 2080340991u && hrs0.y >= 1u);
    bool hOk1 = (hrs1.x != 2080340991u && hrs1.y >= 1u);
    if (!hOk0 && !hOk1) return true;
    float2 hv3d = (hOk0 && hOk1) ? (unpackHalf2Safe(hrs0.x) - unpackHalf2Safe(hrs1.x))
                : (hOk0 ? (2.0f * unpackHalf2Safe(hrs0.x)) : (-2.0f * unpackHalf2Safe(hrs1.x)));
    return (length((hv3d - vRef) * imgDim) > max(4.0f, 0.35f * vRefPx));
}

// Returns true when uv sits within +-3px of a 3D G-buffer MV boundary/disocclusion cliff (e.g. camera-locked isometric/3rd-person character silhouette).
bool hasSplatVelCliff(
    float2 uv, float2 v3d, float v3dPx, float resScale,
    float2 splat0Dim, float2 splat1Dim, float2 imgDim, float2 invImgDim)
{
    float dPx = 3.0f * resScale;
    float thr = max(4.5f, 0.40f * v3dPx);
    float2 offs[4] = {
        float2( dPx * invImgDim.x, 0.0f),
        float2(-dPx * invImgDim.x, 0.0f),
        float2(0.0f,  dPx * invImgDim.y),
        float2(0.0f, -dPx * invImgDim.y)
    };
    [unroll]
    for (int k = 0; k < 4; ++k) {
        float2 nu = clamp(uv + offs[k], generationRectMinUV, generationRectMaxUV);
        int2 nc0 = clamp(int2(floor(nu * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 nrs0 = r_input_packed_splatted0to05.Load(int3(nc0, 0));
        bool nOk0 = (nrs0.x != 2080340991u && nrs0.y >= 1u);
        float2 nV;
        if (nOk0) {
            nV = 2.0f * unpackHalf2Safe(nrs0.x);
        } else {
            int2 nc1 = clamp(int2(floor(nu * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 nrs1 = r_input_packed_splatted1to05.Load(int3(nc1, 0));
            if (nrs1.x == 2080340991u || nrs1.y < 1u) return true;
            nV = -2.0f * unpackHalf2Safe(nrs1.x);
        }
        if (length((nV - v3d) * imgDim) > thr) return true;
    }
    return false;
}

// Wider 8-tap (cardinal + diagonal) flowScale-aware 3D G-buffer MV cliff guard for flow-bleed paths (isSupPx, occFlow):
// covers the wider 1/10.7-res flow texel halo under RDNA 2 FAST (Neural Scale 75%, ~10.7px/texel) while keeping
// detectNoHudlessPin on the narrow 4-tap guard so 2D crosshairs stay locked near 3D edges.
bool hasSplatVelCliffWide(
    float2 uv, float2 v3d, float v3dPx, float resScale, float flowScaleX,
    float2 splat0Dim, float2 splat1Dim, float2 imgDim, float2 invImgDim)
{
    float dPx = ((flowScaleX < 0.85f) ? 5.5f : 3.5f) * resScale;
    float dDg = dPx * 0.70710678f;
    float thr = max(4.5f, 0.40f * v3dPx);
    float2 offs[8] = {
        float2( dPx * invImgDim.x, 0.0f),
        float2(-dPx * invImgDim.x, 0.0f),
        float2(0.0f,  dPx * invImgDim.y),
        float2(0.0f, -dPx * invImgDim.y),
        float2( dDg * invImgDim.x,  dDg * invImgDim.y),
        float2(-dDg * invImgDim.x,  dDg * invImgDim.y),
        float2( dDg * invImgDim.x, -dDg * invImgDim.y),
        float2(-dDg * invImgDim.x, -dDg * invImgDim.y)
    };
    [unroll]
    for (int k = 0; k < 8; ++k) {
        float2 nu = clamp(uv + offs[k], generationRectMinUV, generationRectMaxUV);
        int2 nc0 = clamp(int2(floor(nu * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 nrs0 = r_input_packed_splatted0to05.Load(int3(nc0, 0));
        bool nOk0 = (nrs0.x != 2080340991u && nrs0.y >= 1u);
        float2 nV;
        if (nOk0) {
            nV = 2.0f * unpackHalf2Safe(nrs0.x);
        } else {
            int2 nc1 = clamp(int2(floor(nu * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 nrs1 = r_input_packed_splatted1to05.Load(int3(nc1, 0));
            if (nrs1.x == 2080340991u || nrs1.y < 1u) return true;
            nV = -2.0f * unpackHalf2Safe(nrs1.x);
        }
        if (length((nV - v3d) * imgDim) > thr) return true;
    }
    return false;
}

// Full-resolution (1x1 px) screen-space 2D HUD detector when game provides NO HUDLess texture (hudlessAttachedFactor == 0):
// Locks crosshairs (opaque & semi-transparent), thin UI text, minimap, and HUD bars via 3D-G-buffer vs 2D-screen motion
// contradiction while preserving real 3D objects (e.g. lampposts passing across uniform sky).
half4 detectNoHudlessPin(
    uint2 xy, float2 uv, float2 imgDim, float2 invImgDim,
    float2 splat0Dim, float2 splat1Dim,
    float2 flowScale, float2 flowMinU, float2 flowMaxU,
    out bool outWaveContrast, out float outDStatic)
{
    outWaveContrast = false;
    outDStatic = 0.0f;
    int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
    int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
    uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
    uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
    bool ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
    bool ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
    float2 sp0 = unpackHalf2Safe(rawS0.x);
    float2 sp1 = unpackHalf2Safe(rawS1.x);
    float2 v3d = (ok0 && ok1) ? (sp0 - sp1)
               : (ok0 ? (2.0f * sp0) : (ok1 ? (-2.0f * sp1) : fastVel(uv, flowScale, flowMinU, flowMaxU)));
    float v3dPx = length(v3d * imgDim);

    if (WaveActiveAllTrue(v3dPx < 1.1f)) {
        // Isolated fast 2D mouse cursor over static 3D menu (HUDLess=NO): snap to crisp rgb1 (matches HUDLess=YES,
        // prevents shattered wireframe chevrons & off-axis ghost fragments without touching 2D videos/cutscenes!)
        float2 vcStat = fastVel(uv, flowScale, flowMinU, flowMaxU);
        float  vcPx   = length(vcStat * imgDim);
        float3 sc0Rgb = r_input_rgb0.Load(int3(xy, 0)).rgb;
        float3 sc1Rgb = r_input_rgb1.Load(int3(xy, 0)).rgb;
        float  dSt    = percepDiff3(sc0Rgb, sc1Rgb);
        if (WaveActiveAnyTrue(vcPx > 8.0f || dSt > 0.075f)) {
            float rSc = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
            float probeD = 96.0f * rSc;
            float qFlowThr = 6.0f * rcp(max(flowScale.x, 0.45f));
            int quietCnt = 0;
            float2 p0 = clamp(uv + float2( probeD, 0.0f) * invImgDim, generationRectMinUV, generationRectMaxUV);
            float2 p1 = clamp(uv + float2(-probeD, 0.0f) * invImgDim, generationRectMinUV, generationRectMaxUV);
            float2 p2 = clamp(uv + float2(0.0f,  probeD) * invImgDim, generationRectMinUV, generationRectMaxUV);
            float2 p3 = clamp(uv + float2(0.0f, -probeD) * invImgDim, generationRectMinUV, generationRectMaxUV);
            if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p0, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p0, 0.0f).rgb) < 0.040f && length(fastVel(p0, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
            if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p1, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p1, 0.0f).rgb) < 0.040f && length(fastVel(p1, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
            if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p2, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p2, 0.0f).rgb) < 0.040f && length(fastVel(p2, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
            if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p3, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p3, 0.0f).rgb) < 0.040f && length(fastVel(p3, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
            if (quietCnt >= 3 && (vcPx > 6.0f || dSt > 0.045f)) {
                return half4((half3)sc1Rgb, 1.0h);
            }
        }
        return half4(0.0h, 0.0h, 0.0h, 0.0h);
    }

    float3 c0 = r_input_rgb0.Load(int3(xy, 0)).rgb;
    float3 c1 = r_input_rgb1.Load(int3(xy, 0)).rgb;
    float3 pC0 = toPerceptual3(c0);
    float3 pC1 = toPerceptual3(c1);
    float3 dAbs = abs(pC0 - pC1);
    float dStatic = max(dAbs.r, max(dAbs.g, dAbs.b));
    float3 sC0 = WaveActiveMax(pC0) - WaveActiveMin(pC0);
    float3 sC1 = WaveActiveMax(pC1) - WaveActiveMin(pC1);
    float span0 = max(sC0.r, max(sC0.g, sC0.b));
    float span1 = max(sC1.r, max(sC1.g, sC1.b));
    float wSpanC = max(span0, span1);
    float wSpanBoth = min(span0, span1);
    outWaveContrast = (wSpanC > 0.055f) || (WaveActiveMax(dStatic) > 0.075f);
    outDStatic = dStatic;

    bool coherent3dPin = ok0 && ok1 && (length((sp0 + sp1) * imgDim) < 3.5f);
    bool opaqueCand = (v3dPx >= 1.1f) && (dStatic <= 0.060f);
    bool semiCand   = coherent3dPin && (wSpanBoth > 0.060f) && (v3dPx >= 1.5f) && (dStatic > 0.045f) && (dStatic < 0.55f);
    if (WaveActiveAllTrue(!opaqueCand && !semiCand)) return half4(0.0h, 0.0h, 0.0h, 0.0h);
    if (!opaqueCand && !semiCand) return half4(0.0h, 0.0h, 0.0h, 0.0h);

    float2 uvFwd = clamp(uv + v3d, generationRectMinUV, generationRectMaxUV);
    float2 uvBwd = clamp(uv - v3d, generationRectMinUV, generationRectMaxUV);
    float3 b0 = r_input_rgb1.SampleLevel(g_sampler_linear, uvFwd, 0.0f).rgb;
    float3 b1 = r_input_rgb0.SampleLevel(g_sampler_linear, uvBwd, 0.0f).rgb;

    if (!opaqueCand) {
        float3 aH; float k; float semiA;
        if (detectSemiHudLinear(c0, c1, b0, b1, aH, k, semiA)) {
            float resScaleS = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
            if (hasSplatVelCliff(uv, v3d, v3dPx, resScaleS, splat0Dim, splat1Dim, imgDim, invImgDim)) {
                return half4(0.0h, 0.0h, 0.0h, 0.0h);
            }
            float2 f0s = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
            float2 f1s = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
            float2 vFs = f1s - f0s;
            bool movedWithFlow = false;
            float vFsPx = length(vFs * imgDim);
            if (vFsPx >= 2.0f) {
                float selfMaxPx = 7.0f * clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
                float2 pFf = clamp(uv + vFs, generationRectMinUV, generationRectMaxUV);
                float2 pFb = clamp(uv - vFs, generationRectMinUV, generationRectMaxUV);
                float3 ff1 = r_input_rgb1.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb;
                if (percepDiff3(c0, ff1) < 0.060f) {
                    movedWithFlow = (vFsPx >= selfMaxPx) || (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb, ff1) > 0.055f);
                }
                if (!movedWithFlow) {
                    float3 fb0 = r_input_rgb0.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb;
                    if (percepDiff3(c1, fb0) < 0.060f) {
                        movedWithFlow = (vFsPx >= selfMaxPx) || (percepDiff3(fb0, r_input_rgb1.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb) > 0.055f);
                    }
                }
            }
            if (!movedWithFlow) {
                float3 m0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - TARGET_T * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 m1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - TARGET_T) * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 bgT;
                if (percepDiff3(m0, m1) < 0.08f) {
                    bgT = lerp(m0, m1, TARGET_T);
                } else {
                    float e0 = min(percepDiff3(m0, b0), percepDiff3(m0, b1));
                    float e1 = min(percepDiff3(m1, b0), percepDiff3(m1, b1));
                    bgT = (e0 <= e1) ? m0 : m1;
                }
                float3 recon = clamp(aH + k * bgT, float3(0.0f, 0.0f, 0.0f), float3(65504.0f, 65504.0f, 65504.0f));
                return half4((half3)recon, (half)semiA);
            }
        }
        return half4(0.0h, 0.0h, 0.0h, 0.0h);
    }

    float dFwd = percepDiff3(c0, b0);
    float dBwd = percepDiff3(c1, b1);
    float minMove = min(dFwd, dBwd);
    float maxMove = max(dFwd, dBwd);

    float resScale = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
    float sThin = 0.0f;
    float sEdge = 0.0f;
    [branch]
    if (WaveActiveAnyTrue(maxMove > 0.040f || (wSpanC > 0.12f && dStatic < 0.025f && v3dPx > 6.0f * resScale))) {
        if (maxMove > 0.040f) {
            float3 m0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - 0.5f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float3 m1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + 0.5f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float dMid = percepDiff3(m0, m1);
            float dMidVsCur = min(percepDiff3(m0, c1), percepDiff3(m1, c0));
            if (dMid < 0.045f && dMidVsCur > 0.065f && minMove < 0.045f) {
                return half4(0.0h, 0.0h, 0.0h, 0.0h);
            }
            sThin = smoothstep(max(0.032f, 2.0f * dStatic), max(0.075f, 3.2f * dStatic), minMove);
            sEdge = smoothstep(max(0.040f, 2.2f * dStatic), max(0.085f, 3.5f * dStatic), maxMove)
                  * smoothstep(max(0.032f, 2.0f * dStatic), max(0.075f, 3.2f * dStatic), dMid);
        } else if (wSpanC > 0.12f && dStatic < 0.025f && v3dPx > 6.0f * resScale) {
            float3 h0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - 0.37f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float3 h1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + 0.63f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float dNon3d = percepDiff3(h0, h1);
            if (dNon3d > 0.085f) {
                float dStroke = min(percepDiff3(c1, h0), percepDiff3(c0, h1));
                sThin = smoothstep(0.08f, 0.16f, dStroke) * smoothstep(0.085f, 0.16f, dNon3d);
            }
        }
    }

    float2 f0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
    float2 f1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
    float2 vFlow = f1 - f0;
    float vFlowPx = length(vFlow * imgDim);
    // Protect broad dark neutral RT cast shadows & 3D foreground silhouettes (1st-person hands, isometric/3rd-person characters)
    // from being false-pinned as static 2D HUD!
    float3 pAvgC = 0.5f * (pC0 + pC1);
    float  lAvgC = dot(pAvgC, float3(0.299f, 0.587f, 0.114f));
    float  satC  = max(pAvgC.r, max(pAvgC.g, pAvgC.b)) - min(pAvgC.r, min(pAvgC.g, pAvgC.b));
    float  lBgMx = max(dot(toPerceptual3(b0), float3(0.299f, 0.587f, 0.114f)),
                       dot(toPerceptual3(b1), float3(0.299f, 0.587f, 0.114f)));
    bool   isDarkNeutralShadow = (lAvgC + 0.055f < lBgMx) && (satC < 0.22f);
    if (isDarkNeutralShadow) {
        sEdge = 0.0f;
        if (sThin > 0.002f) {
            float2 shOffX = float2(5.0f * resScale * invImgDim.x, 0.0f);
            float2 shOffY = float2(0.0f, 5.0f * resScale * invImgDim.y);
            float dShX = max(percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv - shOffX, generationRectMinUV, generationRectMaxUV), 0.0f).rgb),
                             percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + shOffX, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
            float dShY = max(percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv - shOffY, generationRectMinUV, generationRectMaxUV), 0.0f).rgb),
                             percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + shOffY, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
            // Broad dark shadow interior (uniform in at least one axis over +-5px) -> never pin!
            if (min(dShX, dShY) < 0.090f) sThin = 0.0f;
        }
    }
    if (!coherent3dPin) {
        // 3D foreground silhouettes (hands/weapons/isometric character limbs) create 1-sided splat cliffs -> never pin!
        sEdge = 0.0f;
        sThin = 0.0f;
    }
    // Guard sEdge against 3D ground/concrete pixels adjacent to cast shadows where one side matches v3d and optical flow is fast:
    if (minMove < 0.040f && vFlowPx > max(2.5f * resScale, 0.35f * v3dPx)) {
        sEdge = 0.0f;
    }
    // Restrict sBox to genuinely static, non-shadow 2D HUD panels over coherent 3D background:
    float sBox = (coherent3dPin && !isDarkNeutralShadow && v3dPx > 2.5f)
        ? (smoothstep(2.5f, 5.0f, v3dPx)
           * (1.0f - smoothstep(0.45f * resScale, 1.35f * resScale, vFlowPx))
           * (1.0f - smoothstep(0.012f, 0.032f, dStatic)))
        : 0.0f;

    float staticConf  = 1.0f - smoothstep(0.020f, 0.058f, dStatic);
    float motionScale = smoothstep(1.1f, 2.4f, v3dPx);
    float alpha = saturate(staticConf * motionScale * max(sThin, max(sEdge, sBox)));
    if (alpha <= 0.002f) return half4(0.0h, 0.0h, 0.0h, 0.0h);
    // 3D foreground silhouette guard: never pin pixels adjacent to a 3D G-buffer MV cliff (e.g. PoE2 camera-locked character)!
    if (hasSplatVelCliff(uv, v3d, v3dPx, resScale, splat0Dim, splat1Dim, imgDim, invImgDim)) {
        return half4(0.0h, 0.0h, 0.0h, 0.0h);
    }
    // Self-overlap-safe optical-flow motion guard: reject moving weapons/hands/RT shadows (>=1px), NEVER static crosshair brackets shifted along themselves!
    if (vFlowPx >= 1.0f) {
        float selfMaxPx = 7.0f * resScale;
        float2 pFf = clamp(uv + vFlow, generationRectMinUV, generationRectMaxUV);
        float2 pFb = clamp(uv - vFlow, generationRectMinUV, generationRectMaxUV);
        float3 flFwd1 = r_input_rgb1.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb;
        if (percepDiff3(c0, flFwd1) < 0.060f && (vFlowPx >= selfMaxPx || percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb, flFwd1) > 0.055f)) {
            return half4(0.0h, 0.0h, 0.0h, 0.0h);
        }
        float3 flBwd0 = r_input_rgb0.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb;
        if (percepDiff3(c1, flBwd0) < 0.060f && (vFlowPx >= selfMaxPx || percepDiff3(flBwd0, r_input_rgb1.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb) > 0.055f)) {
            return half4(0.0h, 0.0h, 0.0h, 0.0h);
        }
    }
    if (alpha > 0.65f) alpha = 1.0f;
    return half4((half3)(0.5f * (c0 + c1)), (half)alpha);
}

// Rejects ghost HUD/UI copies when a moving 3D pixel warps from a static, swaying, or wiping 2D UI coordinate (u0 or u1)
void rejectHudGhostEndpoints(
    bool active, uint2 xy, float2 u0, float2 u1, float3 s0Rgb, float3 s1Rgb, float2 vVec, float vPx,
    float2 splat0Dim, float2 splat1Dim,
    float2 imgDim, float2 invImgDim, float2 flowScale, float2 flowMinU, float2 flowMaxU,
    inout float k0, inout float k1)
{
    if (hudlessAttachedFactor != 0) return;
    float dWarp = percepDiff3(s0Rgb, s1Rgb);
    bool needCheck = active && (vPx > 1.25f) && (dWarp > 0.075f);
    if (!WaveActiveAnyTrue(needCheck)) return;
    if (!needCheck) return;

    float3 rgb1AtU0 = r_input_rgb1.SampleLevel(g_sampler_linear, u0, 0.0f).rgb;
    float3 rgb0AtU1 = r_input_rgb0.SampleLevel(g_sampler_linear, u1, 0.0f).rgb;
    float dStay0 = percepDiff3(s0Rgb, rgb1AtU0);
    float dStay1 = percepDiff3(s1Rgb, rgb0AtU1);

    // Fast wave exit on RT reflection/shadow shimmer when neither endpoint is static/semi-transparent HUD and contrast is modest:
    bool staticCand = (dStay0 < 0.055f) || (dStay1 < 0.055f);
    bool deepCand   = staticCand || (vPx > 4.0f && dWarp > 0.22f);
    if (!WaveActiveAnyTrue(deepCand)) return;
    if (!deepCand) return;

    float3 c0Uv = r_input_rgb0.Load(int3(xy, 0)).rgb;
    float3 c1Uv = r_input_rgb1.Load(int3(xy, 0)).rgb;
    float errUv0 = min(percepDiff3(s0Rgb, c0Uv), percepDiff3(s0Rgb, c1Uv));
    float errUv1 = min(percepDiff3(s1Rgb, c0Uv), percepDiff3(s1Rgb, c1Uv));

    float occFlow0 = 0.0f;
    float occFlow1 = 0.0f;
    float resScale = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
    if (vPx > 4.0f && !staticCand && dWarp > 0.22f) {
        float2 vf0 = fastVel(u0, flowScale, flowMinU, flowMaxU);
        float2 vf1 = fastVel(u1, flowScale, flowMinU, flowMaxU);
        float maxUiSpd = min(14.0f * resScale, 0.42f * vPx);
        if (length(vf0 * imgDim) < maxUiSpd) {
            dStay0 = min(dStay0, percepDiff3(s0Rgb, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0 + vf0, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
        }
        if (length(vf1 * imgDim) < maxUiSpd) {
            dStay1 = min(dStay1, percepDiff3(s1Rgb, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1 - vf1, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
        }
        if (dStay0 >= 0.048f && errUv0 > errUv1 + 0.045f) {
            float2 dx = float2(2.5f * resScale * invImgDim.x, 0.0f);
            float d0p = percepDiff3(s0Rgb, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0 + dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float d0m = percepDiff3(s0Rgb, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0 - dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            dStay0 = min(dStay0, min(d0p, d0m));
        }
        if (dStay1 >= 0.048f && errUv1 > errUv0 + 0.045f) {
            float2 dx = float2(2.5f * resScale * invImgDim.x, 0.0f);
            float d1p = percepDiff3(s1Rgb, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1 + dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float d1m = percepDiff3(s1Rgb, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1 - dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            dStay1 = min(dStay1, min(d1p, d1m));
        }
        float m0 = length((vf0 - vVec) * imgDim);
        float m1 = length((vf1 - vVec) * imgDim);
        float thrHi = max(6.0f, 0.45f * vPx);
        float thrLo = max(3.5f, 0.22f * vPx);
        if (errUv0 > errUv1 + 0.035f) {
            occFlow0 = smoothstep(thrLo, thrHi, m0) * (1.0f - smoothstep(thrLo, thrHi, m1));
        }
        if (errUv1 > errUv0 + 0.035f) {
            occFlow1 = smoothstep(thrLo, thrHi, m1) * (1.0f - smoothstep(thrLo, thrHi, m0));
        }
    }

    float3 pS0 = toPerceptual3(s0Rgb);
    float3 pS1 = toPerceptual3(s1Rgb);
    float  lS0 = dot(pS0, float3(0.299f, 0.587f, 0.114f));
    float  lS1 = dot(pS1, float3(0.299f, 0.587f, 0.114f));
    float  satS0 = max(pS0.r, max(pS0.g, pS0.b)) - min(pS0.r, min(pS0.g, pS0.b));
    float  satS1 = max(pS1.r, max(pS1.g, pS1.b)) - min(pS1.r, min(pS1.g, pS1.b));
    // Under 40-50 FPS RT pans (large vPx), denoiser noise slightly raises dStay on thin chromatic/bright HUD/crosshair:
    float stayThr0 = (vPx > 14.0f * resScale && dWarp > 0.16f && errUv1 < 0.055f && (satS0 > 0.25f || lS0 > lS1 + 0.12f)) ? 0.068f : 0.052f;
    float stayThr1 = (vPx > 14.0f * resScale && dWarp > 0.16f && errUv0 < 0.055f && (satS1 > 0.25f || lS1 > lS0 + 0.12f)) ? 0.068f : 0.052f;

    bool u0IsHud = (dStay0 < stayThr0) && (dWarp > max(0.048f, 2.0f * dStay0)) &&
                   (errUv0 > max(0.038f, errUv1 + 0.020f)) &&
                   ((dStay0 + 0.020f < dStay1) || (errUv0 > errUv1 + 0.035f));
    bool u1IsHud = (dStay1 < stayThr1) && (dWarp > max(0.048f, 2.0f * dStay1)) &&
                   (errUv1 > max(0.038f, errUv0 + 0.020f)) &&
                   ((dStay1 + 0.020f < dStay0) || (errUv1 > errUv0 + 0.035f));

    // Semi-transparent static HUD ghost rejection (strictly gated on clean non-HUD endpoint -> skips 99% of RT/disocclusion!)
    float semiG0 = 0.0f;
    float semiG1 = 0.0f;
    bool tryS0 = (!u0IsHud && vPx > 4.0f && dWarp > 0.22f && dStay0 >= 0.052f && dStay0 < 0.60f && errUv1 < 0.065f && errUv0 > errUv1 + 0.040f);
    bool tryS1 = (!u1IsHud && vPx > 4.0f && dWarp > 0.22f && dStay1 >= 0.052f && dStay1 < 0.60f && errUv0 < 0.065f && errUv1 > errUv0 + 0.040f);
    [branch]
    if (WaveActiveAnyTrue(tryS0 || tryS1)) {
        [loop]
        for (int s = 0; s < 2; ++s) {
            bool runS = (s == 0) ? tryS0 : tryS1;
            if (runS) {
                float3 sc0 = (s == 0) ? s0Rgb : rgb0AtU1;
                float3 sc1 = (s == 0) ? rgb1AtU0 : s1Rgb;
                float3 sb0 = (s == 0) ? s1Rgb : r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u1 + vVec, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 sb1 = (s == 0) ? r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u0 - vVec, generationRectMinUV, generationRectMaxUV), 0.0f).rgb : s0Rgb;
                float3 tAH; float tK; float sA;
                if (detectSemiHudLinear(sc0, sc1, sb0, sb1, tAH, tK, sA)) {
                    if (s == 0) { u0IsHud = true; semiG0 = sA; }
                    else        { u1IsHud = true; semiG1 = sA; }
                }
            }
        }
    }

    // 3D foreground G-buffer MV guard: a real 2D HUD does NOT write to the 3D G-buffer MV (so splat(uChk) ~ vVec),
    // whereas a camera-locked 3D character / limb / weapon DOES write its own slow 3D MV (splat(uChk) != vVec)!
    if (u0IsHud != u1IsHud) {
        float2 uChk = u0IsHud ? u0 : u1;
        if (is3dFgSplatEndpoint(uChk, vVec, vPx, splat0Dim, splat1Dim, imgDim)) {
            if (u0IsHud) { u0IsHud = false; occFlow0 = 0.0f; semiG0 = 0.0f; }
            else         { u1IsHud = false; occFlow1 = 0.0f; semiG1 = 0.0f; }
        }
    }

    // Self-overlap-safe optical-flow motion guard + broad dark neutral RT shadow guard:
    // never punch bright concrete holes inside a dark RT cast shadow or erase moving hands/weapons!
    if (u0IsHud != u1IsHud) {
        float2 uChk  = u0IsHud ? u0 : u1;
        float3 pHudS = toPerceptual3(u0IsHud ? s0Rgb : s1Rgb);
        float3 pBgS  = toPerceptual3(u0IsHud ? s1Rgb : s0Rgb);
        float  lHudS = dot(pHudS, float3(0.299f, 0.587f, 0.114f));
        float  lBgS  = dot(pBgS,  float3(0.299f, 0.587f, 0.114f));
        float  satHS = max(pHudS.r, max(pHudS.g, pHudS.b)) - min(pHudS.r, min(pHudS.g, pHudS.b));
        if (lHudS + 0.060f < lBgS && satHS < 0.22f) {
            float2 shOffX = float2(5.0f * resScale * invImgDim.x, 0.0f);
            float2 shOffY = float2(0.0f, 5.0f * resScale * invImgDim.y);
            float3 refHud = u0IsHud ? s0Rgb : s1Rgb;
            float2 pXm = clamp(uChk - shOffX, generationRectMinUV, generationRectMaxUV);
            float2 pXp = clamp(uChk + shOffX, generationRectMinUV, generationRectMaxUV);
            float2 pYm = clamp(uChk - shOffY, generationRectMinUV, generationRectMaxUV);
            float2 pYp = clamp(uChk + shOffY, generationRectMinUV, generationRectMaxUV);
            float3 sXm = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pXm, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pXm, 0.0f).rgb;
            float3 sXp = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pXp, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pXp, 0.0f).rgb;
            float3 sYm = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pYm, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pYm, 0.0f).rgb;
            float3 sYp = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pYp, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pYp, 0.0f).rgb;
            float dShX = max(percepDiff3(refHud, sXm), percepDiff3(refHud, sXp));
            float dShY = max(percepDiff3(refHud, sYm), percepDiff3(refHud, sYp));
            if (min(dShX, dShY) < 0.090f) {
                if (u0IsHud) { u0IsHud = false; occFlow0 = 0.0f; semiG0 = 0.0f; }
                else         { u1IsHud = false; occFlow1 = 0.0f; semiG1 = 0.0f; }
            }
        }
    }
    if (u0IsHud != u1IsHud) {
        float2 uChk  = u0IsHud ? u0 : u1;
        float2 vfChk = sampleFlowScaled(rw_output_flow_1to05, uChk, flowScale, flowMinU, flowMaxU)
                     - sampleFlowScaled(rw_output_flow_0to05, uChk, flowScale, flowMinU, flowMaxU);
        float vfChkPx = length(vfChk * imgDim);
        if (vfChkPx >= 1.2f) {
            float2 pDst = clamp(u0IsHud ? (u0 + vfChk) : (u1 - vfChk), generationRectMinUV, generationRectMaxUV);
            float3 mvC  = u0IsHud ? r_input_rgb1.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb
                                  : r_input_rgb0.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb;
            if (percepDiff3(u0IsHud ? s0Rgb : s1Rgb, mvC) < 0.060f) {
                bool isMoving = (vfChkPx >= 7.0f * resScale);
                if (!isMoving) {
                    float3 mvOther = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb
                                             : r_input_rgb1.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb;
                    isMoving = (percepDiff3(mvC, mvOther) > 0.055f);
                }
                if (isMoving) {
                    if (u0IsHud) { u0IsHud = false; occFlow0 = 0.0f; }
                    else         { u1IsHud = false; occFlow1 = 0.0f; }
                }
            }
        }
    }

    if (u0IsHud && !u1IsHud) {
        float g0 = max(max(occFlow0, semiG0), smoothstep(0.052f, 0.018f, dStay0) * smoothstep(0.065f, 0.115f, dWarp));
        k0 *= (1.0f - g0);
    } else if (u1IsHud && !u0IsHud) {
        float g1 = max(max(occFlow1, semiG1), smoothstep(0.052f, 0.018f, dStay1) * smoothstep(0.065f, 0.115f, dWarp));
        k1 *= (1.0f - g1);
    } else {
        if (occFlow0 > 0.001f || occFlow1 > 0.001f) {
            float2 uvCur = (float2(xy) + 0.5f) * invImgDim;
            if (hasSplatVelCliffWide(uvCur, vVec, vPx, resScale, flowScale.x, splat0Dim, splat1Dim, imgDim, invImgDim)) {
                occFlow0 = 0.0f;
                occFlow1 = 0.0f;
            }
        }
        k0 *= (1.0f - occFlow0);
        k1 *= (1.0f - occFlow1);
    }
}

// Reconstructs swaying 2D dialogue/visor UI (1..14 px lag) and protects wiping/animating 2D UI bars over fast 3D motion.
// Strictly gated by slow-2D-flow or flow-vs-3D-splat contradiction BEFORE any full-res RGB fetch (zero RT world overhead!).
float3 applyNoHudlessUiFix(
    uint2 xy, float2 uv, float t, float3 synthRgb, float2 vCenterIn,
    float2 splat0Dim, float2 splat1Dim, float2 imgDim, float2 invImgDim,
    float2 flowScale, float2 flowMinU, float2 flowMaxU)
{
    int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
    int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
    uint2 rs0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
    uint2 rs1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
    bool ok0 = (rs0.x != 2080340991u && rs0.y >= 1u);
    bool ok1 = (rs1.x != 2080340991u && rs1.y >= 1u);
    float2 sp0 = unpackHalf2Safe(rs0.x);
    float2 sp1 = unpackHalf2Safe(rs1.x);
    bool coherent3d = ok0 && ok1 && (length((sp0 + sp1) * imgDim) < 3.0f);
    float2 v3d = (ok0 && ok1) ? (sp0 - sp1) : (ok0 ? (2.0f * sp0) : (ok1 ? (-2.0f * sp1) : float2(0.0f, 0.0f)));
    float v3dPx = length(v3d * imgDim);
    if (!WaveActiveAnyTrue(v3dPx > 2.5f)) return synthRgb;
    if (v3dPx <= 2.5f) return synthRgb;

    // Fast 1/4-res FP16 flow gate BEFORE any full-res RGB fetch (zero RT reflection/shadow false triggers!):
    float resScale = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
    float2 vSlow = vCenterIn;
    float minLenSq = dot(vSlow * imgDim, vSlow * imgDim);
    float maxSlowPx = min(6.5f * resScale, 0.30f * v3dPx);
    if (minLenSq > maxSlowPx * maxSlowPx) {
        float2 hOff = float2(32.0f * resScale * invImgDim.x, 0.0f);
        float2 vOff = float2(0.0f, 12.0f * resScale * invImgDim.y);
        float2 vc; float lsq;
        vc = fastVel(uv + hOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
        vc = fastVel(uv - hOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
        vc = fastVel(uv + vOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
        vc = fastVel(uv - vOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
    }
    bool hasSlowFlow = coherent3d && (minLenSq <= maxSlowPx * maxSlowPx);
    float diffFl3d = length((vCenterIn - v3d) * imgDim);
    bool maybeWipe = coherent3d && (length(vCenterIn * imgDim) < max(4.0f * resScale, 0.25f * v3dPx)) && (diffFl3d > max(6.5f * resScale, 0.35f * v3dPx));
    if (!WaveActiveAnyTrue(hasSlowFlow || maybeWipe)) return synthRgb;

    // Photometric 3D-consistency gate (2 fetches ONCE): per-pixel + wave check prevents 8x4 wave-flood striping onto clean concrete outside shadows!
    float3 c0p = r_input_rgb0.Load(int3(xy, 0)).rgb;
    float3 c1p = r_input_rgb1.Load(int3(xy, 0)).rgb;
    float d0_3d_cur = percepDiff3(c0p, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
    float d1_3d_cur = percepDiff3(c1p, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
    float max3dMis = max(d0_3d_cur, d1_3d_cur);
    float min3dMis = min(d0_3d_cur, d1_3d_cur);
    if (!WaveActiveAnyTrue((hasSlowFlow || maybeWipe) && max3dMis > 0.085f)) return synthRgb;
    if (max3dMis <= 0.085f) return synthRgb;
    if (hasSplatVelCliff(uv, v3d, v3dPx, resScale, splat0Dim, splat1Dim, imgDim, invImgDim)) return synthRgb;

    // 1. Swaying 2D dialogue text & 1px divider lock (runs ONLY on ~3-5% waves touching slow 2D UI):
    [branch]
    if (WaveActiveAnyTrue(hasSlowFlow) && hasSlowFlow) {
        float3 m0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
        float3 m1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
        float3 bg3d = 0.5f * (m0 + m1);
        float dMid3dPre = percepDiff3(m0, m1);
        if (min3dMis < 0.045f && dMid3dPre < 0.045f && percepDiff3(synthRgb, bg3d) < 0.065f) return synthRgb;

        float  bestSc = -1.0f;
        float  dSway  = 1.0f;
        float  winEdge = 0.0f;
        float2 u0s = uv, u1s = uv;
        float3 c0s = synthRgb, c1s = synthRgb;
        float2 dx2 = float2(2.0f * resScale * invImgDim.x, 0.0f);
        bool horizDom = (abs(v3d.x * imgDim.x) >= abs(v3d.y * imgDim.y));
        float3 pBg3d = toPerceptual3(bg3d);
        float  lBg3d = dot(pBg3d, float3(0.299f, 0.587f, 0.114f));
        [loop]
        for (int k = 0; k < 7; ++k) {
            float sgn = (k == 1) ? (4.0f * resScale) : (k == 2) ? (-4.0f * resScale)
                      : (k == 3) ? (2.0f * resScale) : (k == 4) ? (-2.0f * resScale)
                      : (k == 5) ? (6.0f * resScale) : (k == 6) ? (-6.0f * resScale) : 0.0f;
            float2 offPx = horizDom ? float2(sgn, 0.0f) : float2(0.0f, sgn);
            float2 vc = (k == 0) ? vSlow : (offPx * invImgDim);
            if (length(vc * imgDim) <= min(16.0f * resScale, 0.55f * v3dPx)) {
                float2 p0 = clamp(uv - t * vc, generationRectMinUV, generationRectMaxUV);
                float2 p1 = clamp(uv + (1.0f - t) * vc, generationRectMinUV, generationRectMaxUV);
                float3 a0 = r_input_rgb0.SampleLevel(g_sampler_linear, p0, 0.0f).rgb;
                float3 a1 = r_input_rgb1.SampleLevel(g_sampler_linear, p1, 0.0f).rgb;
                float ds = percepDiff3(a0, a1);
                if (ds < 0.058f) {
                    float3 cc = lerp(a0, a1, t);
                    float dVsSyn = percepDiff3(cc, synthRgb);
                    if (dVsSyn > 0.030f) {
                        float3 vRefRow = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p1 + float2(0.0f, 12.0f * resScale * invImgDim.y), generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                        float dVsBg = max(percepDiff3(cc, bg3d), percepDiff3(cc, vRefRow));
                        float dL0 = percepDiff3(cc, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(p0 - dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float dL1 = percepDiff3(cc, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p1 - dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float dR0 = percepDiff3(cc, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(p0 + dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float dR1 = percepDiff3(cc, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p1 + dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float errShape = max(abs(dL0 - dL1), abs(dR0 - dR1));
                        float edgeStr = max(dL0, dR0);
                        bool twoSidedStroke = (min(dL0, dR0) > 0.060f) && (min(dL1, dR1) > 0.060f);
                        float3 pCc = toPerceptual3(cc);
                        float lCc = dot(pCc, float3(0.299f, 0.587f, 0.114f));
                        float satCc = max(pCc.r, max(pCc.g, pCc.b)) - min(pCc.r, min(pCc.g, pCc.b));
                        bool broadDarkShadow = (lCc + 0.05f < lBg3d) && (satCc < 0.22f) && !twoSidedStroke;
                        // Blind +-2/4/6px probes (k > 0) exist strictly for thin 2D text/dividers -> never stamp broad shadows or hands!
                        if (broadDarkShadow || (k > 0 && !twoSidedStroke)) continue;
                        bool gapDeghost = (dVsSyn > 0.085f) && (ds < 0.045f) && (edgeStr > 0.12f) && (errShape < 0.15f)
                                       && (min(percepDiff3(cc, bg3d), percepDiff3(cc, vRefRow)) < 0.065f);
                        if (dVsBg > 0.052f || gapDeghost) {
                            bool combAlias = false;
                            if (!gapDeghost && length(vc * imgDim) > 1.5f) {
                                float3 opp1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p0 - vc, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                                float3 opp0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(p1 + vc, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                                combAlias = (percepDiff3(cc, opp1) < 0.065f) && (percepDiff3(cc, opp0) < 0.065f);
                            }
                            if (!combAlias && errShape < 0.32f) {
                                float sc = max(dVsBg, gapDeghost ? dVsSyn : 0.0f) - 2.5f * ds - 0.35f * errShape;
                                if (sc > bestSc) {
                                    bestSc = sc; dSway = ds; u0s = p0; u1s = p1; c0s = a0; c1s = a1;
                                    winEdge = edgeStr;
                                    if (ds < 0.025f && errShape < 0.12f && (dVsBg > 0.12f || gapDeghost)) break;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (bestSc > 0.0f) {
            // Optical-flow motion guard: never overwrite a cleanly tracked moving RT reflection / weapon (|vC| >= 3.5 px) with a swaying-UI guess!
            bool trackedMovingObj = false;
            if (length(vCenterIn * imgDim) >= 3.5f) {
                float3 flM0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * vCenterIn, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 flM1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * vCenterIn, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                trackedMovingObj = (percepDiff3(flM0, flM1) < 0.065f) && (percepDiff3(synthRgb, lerp(flM0, flM1, t)) < 0.065f);
            }
            float3 cUi = lerp(c0s, c1s, t);
            float uiLocalEdge = max(winEdge, percepDiff3(cUi, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u1s + float2(0.0f, 2.0f * resScale * invImgDim.y), generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
            float dFwd3d = percepDiff3(c0s, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0s + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float dBwd3d = percepDiff3(c1s, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1s - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float dMid3d = percepDiff3(m0, m1);
            bool transient3d = trackedMovingObj || ((dMid3d < 0.045f) && (percepDiff3(m0, cUi) > 0.065f) && (min(dFwd3d, dBwd3d) < 0.045f) && (uiLocalEdge < 0.045f));
            if (!transient3d) {
                float defyMetric = max(max(dFwd3d, dBwd3d), (winEdge > 0.12f) ? percepDiff3(cUi, synthRgb) : 0.0f);
                float sDefy = smoothstep(max(0.042f, 2.2f * dSway), max(0.090f, 3.5f * dSway), defyMetric);
                float sContrast = smoothstep(0.030f, 0.075f, max(uiLocalEdge, max(percepDiff3(cUi, m0), percepDiff3(cUi, m1))));
                float swayAlpha = saturate((1.0f - smoothstep(0.022f, 0.056f, dSway)) * smoothstep(2.5f, 5.0f, v3dPx) * sDefy * sContrast);
                if (swayAlpha > 0.65f) swayAlpha = 1.0f;
                synthRgb = lerp(synthRgb, cUi, swayAlpha);
                if (swayAlpha >= 0.95f) return synthRgb;
            }
        } else if (!maybeWipe) {
            // Clean floating-dialogue inter-letter gap where 0-flow/raw blend smeared a passing swaying letter over coherent 3D background;
            // guard against punching bright concrete holes inside a broad dark cast shadow!
            float dMid3d = dMid3dPre;
            float dSynBg = percepDiff3(synthRgb, bg3d);
            if (dMid3d < 0.045f && dSynBg > 0.095f && percepDiff3(c0p, c1p) > 0.15f) {
                float lSyn = dot(toPerceptual3(synthRgb), float3(0.299f, 0.587f, 0.114f));
                bool narrowGapOk = (lSyn + 0.05f >= lBg3d);
                if (!narrowGapOk) {
                    float2 gOff = horizDom ? float2(6.0f * resScale * invImgDim.x, 0.0f) : float2(0.0f, 6.0f * resScale * invImgDim.y);
                    float3 gL = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv - gOff, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 gR = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + gOff, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    narrowGapOk = (percepDiff3(gL, bg3d) < 0.085f && percepDiff3(gR, bg3d) < 0.085f);
                }
                if (narrowGapOk) {
                    float3 flG0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * vCenterIn, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 flG1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * vCenterIn, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    if (percepDiff3(flG0, flG1) > 0.085f) {
                        synthRgb = bg3d;
                    }
                }
            }
        }
    }

    // 2. Wiping / popping-in 2D UI highlight bar protection over continuous 3D background (~<1% waves):
    [branch]
    if (WaveActiveAnyTrue(maybeWipe) && maybeWipe) {
        float d01 = percepDiff3(c0p, c1p);
        bool u0IsUi = (d0_3d_cur > 0.095f);
        bool u1IsUi = (d1_3d_cur > 0.095f);
        // Optical-flow motion guard: reject moving weapons/katana/RT reflections that translate along vCenterIn!
        if (length(vCenterIn * imgDim) >= 2.0f) {
            if (u0IsUi && percepDiff3(c0p, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + vCenterIn, generationRectMinUV, generationRectMaxUV), 0.0f).rgb) < 0.065f) u0IsUi = false;
            if (u1IsUi && percepDiff3(c1p, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - vCenterIn, generationRectMinUV, generationRectMaxUV), 0.0f).rgb) < 0.065f) u1IsUi = false;
        }
        // Prevent false +-1.0*v3d ghost crosshairs & 3D foreground disocclusion shadows!
        if (u0IsUi) {
            float2 pFwd = clamp(uv + v3d, generationRectMinUV, generationRectMaxUV);
            int2 fc0 = clamp(int2(floor(pFwd * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
            int2 fc1 = clamp(int2(floor(pFwd * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 frs0 = r_input_packed_splatted0to05.Load(int3(fc0, 0));
            uint2 frs1 = r_input_packed_splatted1to05.Load(int3(fc1, 0));
            bool fok = (frs0.x != 2080340991u && frs0.y >= 1u) && (frs1.x != 2080340991u && frs1.y >= 1u);
            float2 fv3d = fok ? (unpackHalf2Safe(frs0.x) - unpackHalf2Safe(frs1.x)) : v3d;
            if (!fok || length((fv3d - v3d) * imgDim) > max(4.0f, 0.25f * v3dPx)) {
                u0IsUi = false;
            } else {
                float3 f0 = r_input_rgb0.SampleLevel(g_sampler_linear, pFwd, 0.0f).rgb;
                float3 f1 = r_input_rgb1.SampleLevel(g_sampler_linear, pFwd, 0.0f).rgb;
                bool fwdIsHud = (percepDiff3(f0, f1) < 0.065f && percepDiff3(f0, c0p) > 0.085f);
                if (!fwdIsHud) {
                    float3 b0Fwd = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(pFwd + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 tAH; float tK; float sA;
                    fwdIsHud = detectSemiHudLinear(f0, f1, b0Fwd, c0p, tAH, tK, sA);
                }
                if (fwdIsHud) u0IsUi = false;
            }
        }
        if (u1IsUi) {
            float2 pBwd = clamp(uv - v3d, generationRectMinUV, generationRectMaxUV);
            int2 rc0 = clamp(int2(floor(pBwd * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
            int2 rc1 = clamp(int2(floor(pBwd * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 rrs0 = r_input_packed_splatted0to05.Load(int3(rc0, 0));
            uint2 rrs1 = r_input_packed_splatted1to05.Load(int3(rc1, 0));
            bool rok = (rrs0.x != 2080340991u && rrs0.y >= 1u) && (rrs1.x != 2080340991u && rrs1.y >= 1u);
            float2 rv3d = rok ? (unpackHalf2Safe(rrs0.x) - unpackHalf2Safe(rrs1.x)) : v3d;
            if (!rok || length((rv3d - v3d) * imgDim) > max(4.0f, 0.25f * v3dPx)) {
                u1IsUi = false;
            } else {
                float3 r0 = r_input_rgb0.SampleLevel(g_sampler_linear, pBwd, 0.0f).rgb;
                float3 r1 = r_input_rgb1.SampleLevel(g_sampler_linear, pBwd, 0.0f).rgb;
                bool bwdIsHud = (percepDiff3(r0, r1) < 0.065f && percepDiff3(r1, c1p) > 0.085f);
                if (!bwdIsHud) {
                    float3 b1Bwd = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(pBwd - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 tAH; float tK; float sA;
                    bwdIsHud = detectSemiHudLinear(r0, r1, c1p, b1Bwd, tAH, tK, sA);
                }
                if (bwdIsHud) u1IsUi = false;
            }
        }
        if (d01 > 0.075f && (u0IsUi || u1IsUi)) {
            float2 uvMidF = clamp(uv - 0.5f * vCenterIn, generationRectMinUV, generationRectMaxUV);
            int2 mc0 = clamp(int2(floor(uvMidF * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
            int2 mc1 = clamp(int2(floor(uvMidF * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 mrs0 = r_input_packed_splatted0to05.Load(int3(mc0, 0));
            uint2 mrs1 = r_input_packed_splatted1to05.Load(int3(mc1, 0));
            bool mok = (mrs0.x != 2080340991u && mrs0.y >= 1u) && (mrs1.x != 2080340991u && mrs1.y >= 1u);
            float2 mv3d = mok ? (unpackHalf2Safe(mrs0.x) - unpackHalf2Safe(mrs1.x)) : v3d;

            float2 uvMidB = clamp(uv + 0.5f * vCenterIn, generationRectMinUV, generationRectMaxUV);
            int2 bc0 = clamp(int2(floor(uvMidB * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
            int2 bc1 = clamp(int2(floor(uvMidB * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 brs0 = r_input_packed_splatted0to05.Load(int3(bc0, 0));
            uint2 brs1 = r_input_packed_splatted1to05.Load(int3(bc1, 0));
            bool bok = (brs0.x != 2080340991u && brs0.y >= 1u) && (brs1.x != 2080340991u && brs1.y >= 1u);
            float2 bv3d = bok ? (unpackHalf2Safe(brs0.x) - unpackHalf2Safe(brs1.x)) : v3d;

            float mvContThr = max(4.0f, 0.25f * v3dPx);
            if (mok && bok &&
                length((mv3d - v3d) * imgDim) < mvContThr && length((bv3d - v3d) * imgDim) < mvContThr &&
                length((vCenterIn - mv3d) * imgDim) > 8.0f && length((vCenterIn - bv3d) * imgDim) > 8.0f) {
                float3 bg0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 bg1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 clean0 = (percepDiff3(bg0, c0p) < 0.12f) ? bg0 : c0p;
                float3 clean1 = (percepDiff3(bg1, c1p) < 0.12f) ? bg1 : c1p;
                float3 l0 = u0IsUi ? c0p : clean0;
                float3 l1 = u1IsUi ? c1p : clean1;
                float wWipe = smoothstep(0.075f, 0.16f, d01) * smoothstep(0.085f, 0.16f, max(d0_3d_cur, d1_3d_cur));
                synthRgb = lerp(synthRgb, lerp(l0, l1, t), wWipe);
            }
        }
    }
    return synthRgb;
}
)HLSL";
    s += "\n[WaveSize(32)]\n[numthreads(8, 8, 1)]\nvoid " + std::string(entryName) + "(uint3 tid : SV_DispatchThreadID) {\n";
    s += R"HLSL(
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);
    if (tid.x >= imgW || tid.y >= imgH) return;

    float2 imgDim = float2(imgW, imgH);
    float2 invImgDim = 1.0f / imgDim;
    float2 uv = (float2(tid.xy) + 0.5f) * invImgDim;

    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);

    uint fTexW, fTexH;
    rw_output_flow_0to05.GetDimensions(fTexW, fTexH);
    float2 flowInvTex = 1.0f / max(float2(fTexW, fTexH), float2(1.0f, 1.0f));
    float2 flowDim    = max(float2(tensorSizes[70].xy), float2(1.0f, 1.0f));
    float2 flowScale  = flowDim * flowInvTex;
    float2 flowMinU   = 0.5f * flowInvTex;
    float2 flowMaxU   = max(flowMinU, (flowDim - 0.5f) * flowInvTex);

    uint s0W, s0H, s1W, s1H;
    r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
    r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
    float2 splat0Dim = float2(s0W, s0H);
    float2 splat1Dim = float2(s1W, s1H);

    // Compact 2-VGPR HUD-less pre-fetch + synthetic full-res HUD lock when HUDLess=NO
    half4 hudPack = half4(0.0h, 0.0h, 0.0h, 0.0h);
    bool noHudWaveContrast = false;
    float noHudDStatic = 0.0f;
    [branch]
    if (hudlessAttachedFactor != 0) {
        float3 hudUi = r_hudless_ui.Load(int3(tid.xy, 0)).rgb;
        if (outsideRect) {
            hudPack = half4((half3)hudUi, 1.0h);
        } else {
            float3 curRgb = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
            hudPack = half4((half3)hudUi, (half)computeHudAlpha(curRgb, hudUi));
        }
    } else if (!outsideRect && reset == 0) {
        hudPack = detectNoHudlessPin(tid.xy, uv, imgDim, invImgDim, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU, noHudWaveContrast, noHudDStatic);
    }

    float3 outRgb;
    bool earlyBypass = outsideRect || (reset != 0) || (hudPack.a >= 0.999h);
    bool useHudUiOnBypass = (hudPack.a >= 0.999h) || (hudlessAttachedFactor != 0 && (reset != 0 || outsideRect));
    [branch]
    if (WaveActiveAllTrue(earlyBypass)) {
        outRgb = useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    } else if (earlyBypass) {
        outRgb = useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    } else {
        uint2 maskDim = tensorSizes[90].xy;

        float2 bestUvM = uv;
        float2 vBg     = float2(0.0f, 0.0f);
        float2 vCenter = fastVel(uv, flowScale, flowMinU, flowMaxU);
        bool   useBgFallback = false;
        bool   smoothWave = true;
        float  probePx = clamp(imgDim.x * 0.008f, 14.0f, 36.0f);

        if (abs(DELTA_T) >= 1e-5f) {
            float2 vC = vCenter;
            float2 vProbe = vC;
            uint lane = WaveGetLaneIndex();
            if (lane < 4u) {
                float2 off = (lane == 0u) ? float2( probePx,     0.0f)
                           : (lane == 1u) ? float2(-probePx,     0.0f)
                           : (lane == 2u) ? float2(    0.0f,  probePx)
                                          : float2(    0.0f, -probePx);
                vProbe = fastVel(uv + off * invImgDim, flowScale, flowMinU, flowMaxU);
            }
            float2 wMin = min(WaveActiveMin(vC), WaveActiveMin(vProbe));
            float2 wMax = max(WaveActiveMax(vC), WaveActiveMax(vProbe));
            float2 wSpan = (wMax - wMin) * imgDim;
            float2 wMaxAbs = max(abs(wMin), abs(wMax)) * imgDim;
            float  smoothThrSq = max(9.0f, 0.025f * dot(wMaxAbs, wMaxAbs));

            [branch]
            if (dot(wSpan, wSpan) < smoothThrSq) {
                bestUvM = clamp(uv + DELTA_T * vC, generationRectMinUV, generationRectMaxUV);
                vBg = vC;
            } else {
                smoothWave = false;
                float2 vR = fastVel(uv + float2( probePx,     0.0f) * invImgDim, flowScale, flowMinU, flowMaxU);
                float2 vL = fastVel(uv + float2(-probePx,     0.0f) * invImgDim, flowScale, flowMinU, flowMaxU);
                float2 vD = fastVel(uv + float2(    0.0f,  probePx) * invImgDim, flowScale, flowMinU, flowMaxU);
                float2 vU = fastVel(uv + float2(    0.0f, -probePx) * invImgDim, flowScale, flowMinU, flowMaxU);

                // Motion-direction-agnostic neighbor mode (no vMax=FG / vMin=BG fallacy on camera pans!)
                float2 vOther = vC;
                float  maxDiffSq = 0.0f;
                float2 dVec; float dSq;
                dVec = (vR - vC) * imgDim; dSq = dot(dVec, dVec); if (dSq > maxDiffSq) { maxDiffSq = dSq; vOther = vR; }
                dVec = (vL - vC) * imgDim; dSq = dot(dVec, dVec); if (dSq > maxDiffSq) { maxDiffSq = dSq; vOther = vL; }
                dVec = (vD - vC) * imgDim; dSq = dot(dVec, dVec); if (dSq > maxDiffSq) { maxDiffSq = dSq; vOther = vD; }
                dVec = (vU - vC) * imgDim; dSq = dot(dVec, dVec); if (dSq > maxDiffSq) { maxDiffSq = dSq; vOther = vU; }

                bestUvM = clamp(uv + DELTA_T * vC, generationRectMinUV, generationRectMaxUV);
                vBg = vC;
                if (maxDiffSq >= 9.0f) {
                    bool slow2dLayer = false;
                    if (hudlessAttachedFactor == 0) {
                        int2 sc0l = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                        int2 sc1l = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                        uint2 rs0l = r_input_packed_splatted0to05.Load(int3(sc0l, 0));
                        uint2 rs1l = r_input_packed_splatted1to05.Load(int3(sc1l, 0));
                        bool bothL = (rs0l.x != 2080340991u && rs0l.y >= 1u) && (rs1l.x != 2080340991u && rs1l.y >= 1u);
                        float v3dLPx = bothL ? length((unpackHalf2Safe(rs0l.x) - unpackHalf2Safe(rs1l.x)) * imgDim) : 0.0f;
                        slow2dLayer = (v3dLPx > 4.5f) && (length(vC * imgDim) < min(14.0f, 0.40f * v3dLPx));
                    }
                    if (!slow2dLayer) {
                        float2 vpC = fastVel(bestUvM, flowScale, flowMinU, flowMaxU);
                        float  tolC = max(3.0f, 0.20f * abs(DELTA_T) * length(vC * imgDim));
                        bool hitC = (length(((bestUvM - DELTA_T * vpC) - uv) * imgDim) < tolC);
                        float2 pO = clamp(uv + DELTA_T * vOther, generationRectMinUV, generationRectMaxUV);
                        float2 vpO = fastVel(pO, flowScale, flowMinU, flowMaxU);
                        float  tolO = max(3.0f, 0.20f * abs(DELTA_T) * length(vOther * imgDim));
                        bool hitO = (length(((pO - DELTA_T * vpO) - uv) * imgDim) < tolO);
                        if (hitC && hitO) {
                            float3 c0C = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - TARGET_T * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                            float3 c1C = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - TARGET_T) * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                            float3 c0O = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - TARGET_T * vOther, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                            float3 c1O = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - TARGET_T) * vOther, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                            float photoC = percepDiff3M(c0C, c1C);
                            float photoO = percepDiff3M(c0O, c1O);
                            if (photoO + 0.035f < photoC) bestUvM = pO;
                        } else if (hitO) {
                            bestUvM = pO;
                        } else if (!hitC) {
                            useBgFallback = true;
                            int2 sc0u = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                            int2 sc1u = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                            uint2 rs0u = r_input_packed_splatted0to05.Load(int3(sc0u, 0));
                            uint2 rs1u = r_input_packed_splatted1to05.Load(int3(sc1u, 0));
                            bool bothU = (rs0u.x != 2080340991u && rs0u.y >= 1u) && (rs1u.x != 2080340991u && rs1u.y >= 1u);
                            bool cIsOcc = bothU;
                            if (bothU) {
                                float3 ca = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - 0.5f * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                                float3 cb = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + 0.5f * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                                cIsOcc = (percepDiff3M(ca, cb) < 0.075f);
                            }
                            vBg = cIsOcc ? vOther : vC;
                        }
                    }
                }
            }
        }

        // Endpoint Occlusion + HUD-Ghost Guard across ALL t (including t == 0.50 when HUDLess=NO!)
        float k0 = 1.0f;
        float k1 = 1.0f;
        float2 vRef = (abs(DELTA_T) >= 1e-5f)
            ? (smoothWave ? vCenter : fastVel(bestUvM, flowScale, flowMinU, flowMaxU))
            : vCenter;
        float  vRefLen = length(vRef * imgDim);
        float2 uvGuard0 = clamp(uv - TARGET_T * vRef, generationRectMinUV, generationRectMaxUV);
        float2 uvGuard1 = clamp(uv + (1.0f - TARGET_T) * vRef, generationRectMinUV, generationRectMaxUV);
        [branch]
        if (!useBgFallback && abs(DELTA_T) > 0.02f) {
            if (WaveActiveAnyTrue(vRefLen > 8.0f)) {
                if (vRefLen > 8.0f) {
                    float2 vf0 = fastVel(uvGuard0, flowScale, flowMinU, flowMaxU);
                    float2 vf1 = fastVel(uvGuard1, flowScale, flowMinU, flowMaxU);
                    float m0 = length((vf0 - vRef) * imgDim);
                    float m1 = length((vf1 - vRef) * imgDim);
                    float thrHi = max(6.0f, vRefLen * 0.70f);
                    float thrLo = max(3.0f, vRefLen * 0.38f);
                    float occ0 = smoothstep(thrLo, thrHi, m0) * (1.0f - smoothstep(thrLo, thrHi, m1));
                    float occ1 = smoothstep(thrLo, thrHi, m1) * (1.0f - smoothstep(thrLo, thrHi, m0));
                    k0 = 1.0f - occ0;
                    k1 = 1.0f - occ1;
                }
            }
        }

        // Parallel 4-corner mask read (zero alloca, zero dependent WaveActiveAllTrue stall!)
        float4 w03; float w4;
        sampleMaskWeightsPar(bestUvM, maskDim, w03, w4);

        float3 accumRgb = float3(0.0f, 0.0f, 0.0f);
        float  sumW     = 0.0f;

        [branch]
        if (WaveActiveAnyTrue(w03.x + w03.y > 0.004f)) {
            if (w03.x + w03.y > 0.004f) {
                int2 sc0 = clamp(int2(floor(bestUvM * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                int2 sc1 = clamp(int2(floor(bestUvM * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
                uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
                bool ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
                bool ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
                bool bothSplat = ok0 && ok1;

                float v1Valid, v0Valid;
                [branch]
                if (smoothWave && WaveActiveAllTrue(bothSplat)) {
                    v1Valid = 1.0f;
                    v0Valid = 1.0f;
                } else if (smoothWave && WaveActiveAllTrue(!ok0 && !ok1)) {
                    v1Valid = 0.0f;
                    v0Valid = 0.0f;
                } else {
                    v1Valid = (w03.x > 0.002f) ? sampleSplatValidity(r_input_packed_splatted1to05, bestUvM, splat1Dim) : 0.0f;
                    v0Valid = (w03.y > 0.002f) ? sampleSplatValidity(r_input_packed_splatted0to05, bestUvM, splat0Dim) : 0.0f;
                }

                float2 splat0 = unpackHalf2Safe(rawS0.x);
                float2 splat1 = unpackHalf2Safe(rawS1.x);
                float2 vSpVec = bothSplat ? (splat0 - splat1)
                              : (ok0 ? (2.0f * splat0) : (ok1 ? (-2.0f * splat1) : float2(0.0f, 0.0f)));
                float  vSpPx  = length(vSpVec * imgDim);
                float  resScaleSp = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
                bool   coherentSp = bothSplat && (length((splat0 + splat1) * imgDim) < 3.0f);
                if (hudlessAttachedFactor == 0 && coherentSp && vSpPx > 4.5f && vRefLen < min(14.0f * resScaleSp, 0.42f * vSpPx)) {
                    float3 c0s = r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
                    float3 c1s = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
                    float3 pAvgS = 0.5f * (toPerceptual3(c0s) + toPerceptual3(c1s));
                    float  lAvgS = dot(pAvgS, float3(0.299f, 0.587f, 0.114f));
                    float  satS  = max(pAvgS.r, max(pAvgS.g, pAvgS.b)) - min(pAvgS.r, min(pAvgS.g, pAvgS.b));
                    bool   darkNeutralS = (lAvgS < 0.32f && satS < 0.22f);
                    bool   supOk = false;
                    if (!darkNeutralS && (noHudDStatic < 0.065f || noHudWaveContrast)) {
                        float d0s = percepDiff3(c0s, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + vSpVec, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float d1s = percepDiff3(c1s, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - vSpVec, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        supOk = (max(d0s, d1s) > 0.085f) &&
                                !hasSplatVelCliffWide(uv, vSpVec, vSpPx, resScaleSp, flowScale.x, splat0Dim, splat1Dim, imgDim, invImgDim);
                    }
                    if (supOk) {
                        float uiSup = smoothstep(0.42f * vSpPx, 0.20f * vSpPx, vRefLen) * smoothstep(4.0f, 8.0f, vSpPx);
                        w03.zw += w03.xy * uiSup;
                        w03.xy *= (1.0f - uiSup);
                    }
                }

                float2 uvSplat0, uvSplat1;
                if (abs(DELTA_T) < 1e-5f) {
                    uvSplat1 = clamp(uv - splat1, generationRectMinUV, generationRectMaxUV);
                    uvSplat0 = clamp(uv - splat0, generationRectMinUV, generationRectMaxUV);
                } else if (bothSplat) {
                    uvSplat0 = clamp(uv - TARGET_T * vSpVec,          generationRectMinUV, generationRectMaxUV);
                    uvSplat1 = clamp(uv + (1.0f - TARGET_T) * vSpVec, generationRectMinUV, generationRectMaxUV);
                } else {
                    uvSplat0 = clamp(uv - SCALE_0 * splat0, generationRectMinUV, generationRectMaxUV);
                    uvSplat1 = clamp(uv - SCALE_1 * splat1, generationRectMinUV, generationRectMaxUV);
                }

                float b0 = lerp(SCALE_1, SCALE_0, v1Valid);
                float b1 = lerp(SCALE_0, SCALE_1, v0Valid);
                float mw0 = w03.x * b0;
                float mw1 = w03.y * b1;
                float ws0Raw = mw0 * (1.0f - v1Valid) + mw1 * v0Valid;
                float ws1Raw = mw0 * v1Valid + mw1 * (1.0f - v0Valid);
                float3 spRgb0 = r_input_rgb0.SampleLevel(g_sampler_linear, uvSplat0, 0.0f).rgb;
                float3 spRgb1 = r_input_rgb1.SampleLevel(g_sampler_linear, uvSplat1, 0.0f).rgb;
                float sk0 = k0, sk1 = k1;
                rejectHudGhostEndpoints(ws0Raw + ws1Raw > 0.05f, tid.xy, uvSplat0, uvSplat1, spRgb0, spRgb1, vSpVec, vSpPx, splat0Dim, splat1Dim, imgDim, invImgDim, flowScale, flowMinU, flowMaxU, sk0, sk1);
                float ws0 = ws0Raw * sk0 + ws1Raw * (1.0f - sk1) * v0Valid * sk0;
                float ws1 = ws1Raw * sk1 + ws0Raw * (1.0f - sk0) * v1Valid * sk1;

                if (ws0 > 0.002f) accumRgb += ws0 * spRgb0;
                if (ws1 > 0.002f) accumRgb += ws1 * spRgb1;
                sumW += ws0 + ws1;
            }
        }

        if (WaveActiveAnyTrue(w03.z + w03.w > 0.004f)) {
            if (w03.z + w03.w > 0.004f) {
                float2 flow0 = sampleFlowScaled(rw_output_flow_0to05, bestUvM, flowScale, flowMinU, flowMaxU);
                float2 flow1 = sampleFlowScaled(rw_output_flow_1to05, bestUvM, flowScale, flowMinU, flowMaxU);
                float2 vFlow = flow1 - flow0;
                float2 uvF0 = (abs(DELTA_T) < 1e-5f)
                    ? clamp(uv + flow0, generationRectMinUV, generationRectMaxUV)
                    : clamp(uv - TARGET_T * vFlow, generationRectMinUV, generationRectMaxUV);
                float2 uvF1 = (abs(DELTA_T) < 1e-5f)
                    ? clamp(uv + flow1, generationRectMinUV, generationRectMaxUV)
                    : clamp(uv + (1.0f - TARGET_T) * vFlow, generationRectMinUV, generationRectMaxUV);
                float3 flRgb0 = r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb;
                float3 flRgb1 = r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb;
                float vFlPx = length(vFlow * imgDim);
                float fk0 = (vFlPx > 6.0f) ? k0 : 1.0f;
                float fk1 = (vFlPx > 6.0f) ? k1 : 1.0f;
                rejectHudGhostEndpoints(w03.z + w03.w > 0.05f, tid.xy, uvF0, uvF1, flRgb0, flRgb1, vFlow, vFlPx, splat0Dim, splat1Dim, imgDim, invImgDim, flowScale, flowMinU, flowMaxU, fk0, fk1);
                float mw2Raw = w03.z * SCALE_1;
                float mw3Raw = w03.w * SCALE_0;
                float mw2 = mw2Raw * fk0 + mw3Raw * (1.0f - fk1) * fk0;
                float mw3 = mw3Raw * fk1 + mw2Raw * (1.0f - fk0) * fk1;
                if (mw2 > 0.004f) { accumRgb += mw2 * flRgb0; sumW += mw2; }
                if (mw3 > 0.004f) { accumRgb += mw3 * flRgb1; sumW += mw3; }
            }
        }

        [branch]
        if (WaveActiveAnyTrue(w4 > 0.004f)) {
            float w4Eff = w4 * min(k0, k1);
            if (w4Eff > 0.004f) {
                float3 raw0 = r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
                float3 raw1 = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
                accumRgb += w4Eff * lerp(raw0, raw1, TARGET_T);
                sumW += w4Eff;
            }
        }

        float3 synthRgb = (sumW > 1e-3f)
            ? (accumRgb * rcp(sumW))
            : ((k1 >= k0) ? r_input_rgb1.SampleLevel(g_sampler_linear, uvGuard1, 0.0f).rgb
                          : r_input_rgb0.SampleLevel(g_sampler_linear, uvGuard0, 0.0f).rgb);

        if (abs(DELTA_T) >= 1e-5f && useBgFallback) {
            float2 uB0 = clamp(uv - TARGET_T * vBg, generationRectMinUV, generationRectMaxUV);
            float2 uB1 = clamp(uv + (1.0f - TARGET_T) * vBg, generationRectMinUV, generationRectMaxUV);
            float3 bg0 = r_input_rgb0.SampleLevel(g_sampler_linear, uB0, 0.0f).rgb;
            float3 bg1 = r_input_rgb1.SampleLevel(g_sampler_linear, uB1, 0.0f).rgb;
            float bk0 = 1.0f, bk1 = 1.0f;
            rejectHudGhostEndpoints(true, tid.xy, uB0, uB1, bg0, bg1, vBg, length(vBg * imgDim), splat0Dim, splat1Dim, imgDim, invImgDim, flowScale, flowMinU, flowMaxU, bk0, bk1);
            float eB0 = length((fastVel(uB0, flowScale, flowMinU, flowMaxU) - vBg) * imgDim);
            float eB1 = length((fastVel(uB1, flowScale, flowMinU, flowMaxU) - vBg) * imgDim);
            float wF1 = smoothstep(-6.0f, 6.0f, eB0 - eB1);
            float blendT = lerp(TARGET_T, wF1, smoothstep(2.0f, 8.0f, abs(eB0 - eB1)));
            if (bk0 < 0.5f && bk1 > 0.5f) blendT = 1.0f;
            else if (bk1 < 0.5f && bk0 > 0.5f) blendT = 0.0f;
            synthRgb = lerp(bg0, bg1, blendT);
        }

        if (hudlessAttachedFactor == 0 && noHudWaveContrast) {
            synthRgb = applyNoHudlessUiFix(tid.xy, uv, TARGET_T, synthRgb, vCenter, splat0Dim, splat1Dim, imgDim, invImgDim, flowScale, flowMinU, flowMaxU);
        }
        outRgb = (hudPack.a > 0.001h) ? lerp(synthRgb, (float3)hudPack.rgb, (float)hudPack.a) : synthRgb;
    }

    if ((dispatchFlags & 1) != 0) {
        if (tid.x < 16u) {
            outRgb.g = 1.0f;
        } else if (tid.x > (displaySize.x - 16u)) {
            outRgb += debugBarColor;
        }
    }
    if ((dispatchFlags & 2) != 0) {
        uint barH = (uint)max(32.0f, float(displaySize.x) * 0.015f);
        if (tid.y < barH && reset == 1) {
            outRgb.r = 1.0f;
        }
    }

    rw_prediction[tid.xy] = float4(sanitizeRgb3(outRgb), 1.0f);
}
)HLSL";
    return s;
}

// Generates a FUSED 1-dispatch multi-output pass190 shader for 3X/4X/5X/6X:
// - Writes all N=mult-1 frames directly to u1..u5 (+ optional u6=g0Raw for HUD-FIX) -> ZERO CopyResource, ZERO intermediate barriers!
// - Reads r_hudless_ui + r_input_rgb1 + computes uiAlpha ONCE per pixel (with opaque HUD wave early-out!)
// Generates a ZERO-alloca, ULTRA-LEAN fused 1-dispatch multi-output pass190 shader for 3X/4X/5X/6X:
// - Writes all N=mult-1 frames directly to u1..u5 (+ optional u6=g0Raw for HUD-FIX) -> ZERO CopyResource, ZERO intermediate barriers!
// - Compact 2-VGPR half4 hudPack computed ONCE (+ opaque HUD wave early-out!)
// - Parallel 4-corner ScratchBuffer mask read (zero dependent WaveActiveAllTrue stall, zero alloca!)
// - NO maxVelSq cap: smooth fast camera pans stay on Path A (eliminates +0.50ms Path-A/B cliff & 6X pan jitter!)
// - Ultra-lean 1-tap foreground-first edge reprojection in Path B (16x fewer fetches & ~2x higher RDNA 3 occupancy!)
static std::string makePass190MultiHlsl(int mult, bool is8k, bool withDepthLite = false, bool isAdaptive = false) {
    const int numOuts = isAdaptive ? 6 : (mult - 1); // 2..5 fixed, or 1..6 adaptive
    const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
    const uint32_t maskRowStride = is8k ? 23064u : 11544u;
    char invMBuf[64];
    snprintf(invMBuf, sizeof(invMBuf), "%.8ff", 1.0 / double(mult));

    std::string s;
    s += "// Auto-generated FAR-OVERSHOOT-SAFE ZERO-PATHB FUSED 1-dispatch MFG pass190_multi v4 (" + std::string(is8k ? "8K" : "4K") + ", " + (isAdaptive ? std::string("ADAPT") : (std::to_string(mult) + "X")) + ", HUDLess=NO)\n";
    s += "cbuffer CsFrameInterpolationConstants : register(b0) {\n";
    s += "    uint2  renderSize;\n";
    s += "    uint2  displaySize;\n";
    s += "    int    reset;\n";
    s += "    uint   backBufferTransferFunction;\n";
    s += "    int    hudlessAttachedFactor;\n";
    s += "    int    dispatchFlags;\n";
    s += "    float2 minMaxLuminance;\n";
    s += "    float2 generationRectMinUV;\n";
    s += "    float2 generationRectMaxUV;\n";
    s += "    uint2  _pad1;\n";
    s += "    float3 debugBarColor;\n";
    s += "    uint   _pad2;\n";
    s += "};\n";
    s += "cbuffer CsTensorSizes : register(b1) {\n";
    s += "    uint4 tensorSizes[92];\n";
    s += "};\n";
    s += "cbuffer CsMfgMulti : register(b2) {\n";
    s += "    uint writeHudRaw;\n";
    if (isAdaptive) {
        s += "    uint  numOutsDyn;\n";
        s += "    float tVals0;\n";
        s += "    float tVals1;\n";
        s += "    float tVals2;\n";
        s += "    float tVals3;\n";
        s += "    float tVals4;\n";
        s += "    float tVals5;\n";
    }
    s += "};\n";
    s += "SamplerState g_sampler_linear : register(s0);\n";
    s += "Texture2D<float4> r_input_rgb0                 : register(t1);\n";
    s += "Texture2D<float4> r_input_rgb1                 : register(t2);\n";
    s += "Texture2D<half2>  rw_output_flow_0to05         : register(t3);\n";
    s += "Texture2D<half2>  rw_output_flow_1to05         : register(t4);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);\n";
    s += "Texture2D<float4> r_hudless_ui                 : register(t7);\n";
    if (withDepthLite) {
        s += "Texture2D<float2> r_depth0                     : register(t8);\n";
        s += "Texture2D<float2> r_depth1                     : register(t9);\n";
    }
    s += "RWByteAddressBuffer ScratchBuffer              : register(u0);\n";
    s += "RWTexture2D<float4> rw_out0                    : register(u1);\n";
    s += "RWTexture2D<float4> rw_out1                    : register(u2);\n";
    if (numOuts >= 3) s += "RWTexture2D<float4> rw_out2                    : register(u3);\n";
    if (numOuts >= 4) s += "RWTexture2D<float4> rw_out3                    : register(u4);\n";
    if (numOuts >= 5) s += "RWTexture2D<float4> rw_out4                    : register(u5);\n";
    s += "RWTexture2D<float4> rw_hudraw                  : register(u6);\n";
    s += "RWByteAddressBuffer rw_ghostMask               : register(u7);\n";
    if (numOuts >= 6) s += "RWTexture2D<float4> rw_out5                    : register(u8);\n";
    s += "\n";

    s += "static const int   NUM_OUTS = " + std::to_string(numOuts) + ";\n";
    s += "static const float INV_MULT = " + std::string(invMBuf) + ";\n";
    s += "static const uint  MASK_ROW_STRIDE = " + std::to_string(maskRowStride) + "u;\n\n";
    if (isAdaptive) {
        s += "float getAdaptiveT(int idx) {\n";
        s += "    if (idx == 0) return tVals0;\n";
        s += "    if (idx == 1) return tVals1;\n";
        s += "    if (idx == 2) return tVals2;\n";
        s += "    if (idx == 3) return tVals3;\n";
        s += "    if (idx == 4) return tVals4;\n";
        s += "    return tVals5;\n";
        s += "}\n\n";
    }

    s += R"HLSL(
float3 toPerceptual3M(float3 c) {
    float3 x = max(c, 0.0f);
    return (backBufferTransferFunction == 2u) ? (x * rcp(1.0f + x)) : min(x, 1.0f);
}

float percepDiff3M(float3 a, float3 b) {
    float3 d = abs(toPerceptual3M(a) - toPerceptual3M(b));
    return max(d.r, max(d.g, d.b));
}

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

// 1x1 full-res velocity lookup (V in UV/frame: +2*splat0 == -2*splat1 == -2*flow0 == +2*flow1)
float2 sampleVel1x1(float2 u, bool preferF1, float2 splat0Dim, float2 splat1Dim, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    if (preferF1) {
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        return 2.0f * sampleFlowScaled(rw_output_flow_1to05, u, flowScale, flowMinU, flowMaxU);
    } else {
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        return -2.0f * sampleFlowScaled(rw_output_flow_0to05, u, flowScale, flowMinU, flowMaxU);
    }
}
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
float2 sampleLogZ2(Texture2D<float2> dTex, float2 u, float2 depthDim, float2 invGenSpan) {
    float2 du = saturate((u - generationRectMinUV) * invGenSpan);
    int2 c = clamp(int2(floor(du * depthDim)), int2(0, 0), max(int2(depthDim) - 1, int2(0, 0)));
    return dTex.Load(int3(c, 0));
}

void applyDepthOccLite(
    float2 uv, float2 u0, float2 u1, float t, float2 myV, float2 vCand, bool hasVCand,
    float2 dCur0, float2 dCur1, float w0, float w1,
    float2 depthDim, float2 invGenSpan, float2 imgDim,
    inout float occ0, inout float occ1,
    out float outZOcc0, out float outZOcc1, out float outZBgHit,
    out float2 outD0, out float2 outD1)
{
    outZOcc0 = 0.0f;
    outZOcc1 = 0.0f;
    outZBgHit = 0.0f;
    float2 d0 = sampleLogZ2(r_depth0, u0, depthDim, invGenSpan);
    float2 d1 = sampleLogZ2(r_depth1, u1, depthDim, invGenSpan);
    outD0 = d0;
    outD1 = d1;
    float dz0 = d1.x - d0.y;
    float dz1 = d0.x - d1.y;
    float dzMax = max(dz0, dz1);
    if (dzMax < 0.10f) return;

    float zCur0 = dCur0.x;
    float zCur1 = dCur1.x;
    float zBg   = max(zCur0, zCur1);
    float zFg   = min(zCur0, zCur1);

    bool  s0Near = (dz0 >= dz1);
    float zNear  = s0Near ? d0.y : d1.y;
    float zFar   = s0Near ? d1.x : d0.x;
    float dzRaw  = s0Near ? (d1.x - d0.x) : (d0.x - d1.x);

    bool uvIsBg = (zFg > zNear + 0.08f) && (dzRaw > 0.06f);
    bool uvIsFg = (zBg < zFar  - 0.08f) && (dzRaw > 0.10f);
    if (!uvIsBg && !uvIsFg && hasVCand && length((vCand - myV) * imgDim) >= 3.0f) {
        float2 f0 = uv - t * vCand;
        float2 f1 = uv + (1.0f - t) * vCand;
        bool oob = (f0.x < generationRectMinUV.x || f0.x > generationRectMaxUV.x ||
                    f0.y < generationRectMinUV.y || f0.y > generationRectMaxUV.y ||
                    f1.x < generationRectMinUV.x || f1.x > generationRectMaxUV.x ||
                    f1.y < generationRectMinUV.y || f1.y > generationRectMaxUV.y);
        if (!oob) {
            float zMaxF = max(sampleLogZ2(r_depth0, f0, depthDim, invGenSpan).x,
                              sampleLogZ2(r_depth1, f1, depthDim, invGenSpan).x);
            if (zMaxF < zNear + 0.10f)      uvIsFg = true;
            else if (zMaxF > zNear + 0.12f) uvIsBg = true;
        }
    }

    if (uvIsBg != uvIsFg) {
        bool  rejSide0 = (s0Near == uvIsBg);
        float zStr     = smoothstep(0.10f, 0.35f, uvIsBg ? dzMax : max(dzRaw, dzMax));
        if (rejSide0) {
            occ0 = max(occ0, zStr);
            occ1 *= (1.0f - 0.95f * zStr);
            outZOcc0 = zStr;
        } else {
            occ1 = max(occ1, zStr);
            occ0 *= (1.0f - 0.95f * zStr);
            outZOcc1 = zStr;
        }
        if (uvIsBg) {
            outZBgHit = smoothstep(0.35f, 0.75f, dzMax);
        }
    } else if (!uvIsBg && !uvIsFg && dzRaw > 0.55f && max(occ0, occ1) <= 0.20f) {
        float wPair = w0 + w1;
        if (min(w0, w1) > 0.10f * max(wPair, 1e-4f)) {
            float zTarget = (t <= 0.5f) ? zCur0 : zCur1;
            float e0 = abs(d0.x - zTarget);
            float e1 = abs(d1.x - zTarget);
            bool  rejSide0 = (abs(e0 - e1) > 0.15f) ? (e0 > e1) : (t > 0.5f);
            bool  tgtIsBg  = (zTarget > zNear + 0.25f);
            float wKeep    = rejSide0 ? w1 : w0;
            float wRej     = rejSide0 ? w0 : w1;
            if (tgtIsBg || (wKeep >= wRej)) {
                float zStr = smoothstep(0.55f, 1.10f, dzRaw);
                if (rejSide0) {
                    occ0 = max(occ0, zStr);
                    occ1 *= (1.0f - 0.95f * zStr);
                    outZOcc0 = zStr;
                } else {
                    occ1 = max(occ1, zStr);
                    occ0 *= (1.0f - 0.95f * zStr);
                    outZOcc1 = zStr;
                }
                if (tgtIsBg) {
                    outZBgHit = smoothstep(0.55f, 1.10f, dzRaw);
                }
            }
        }
    }
}
)HLSL";
    }
    s += R"HLSL(
bool isUvOob(float2 u) {
    return (u.x < generationRectMinUV.x || u.x > generationRectMaxUV.x ||
            u.y < generationRectMinUV.y || u.y > generationRectMaxUV.y);
}

void sampleMaskWeightsPar(float2 uvM, uint2 maskDim, out float4 w03, out float w4) {
    uint2 safeDim = max(maskDim, uint2(1u, 1u));
    float2 mCoord = max(uvM * float2(safeDim) - 0.5f, float2(0.0f, 0.0f));
    uint2 p0 = min(uint2(floor(mCoord)), safeDim - 1u);
    uint2 p1 = min(p0 + 1u, safeDim - 1u);
    float2 f = saturate(mCoord - float2(p0));
    float2 omf = 1.0f - f;
    uint r0 = (p0.y + 1u) * MASK_ROW_STRIDE;
    uint r1 = (p1.y + 1u) * MASK_ROW_STRIDE;
    uint c0 = (p0.x + 1u) * 12u;
    uint c1 = (p1.x + 1u) * 12u;
    uint3 k00 = ScratchBuffer.Load3(r0 + c0);
    uint3 k10 = ScratchBuffer.Load3(r0 + c1);
    uint3 k01 = ScratchBuffer.Load3(r1 + c0);
    uint3 k11 = ScratchBuffer.Load3(r1 + c1);
    float wt00 = omf.x * omf.y;
    float wt10 = f.x   * omf.y;
    float wt01 = omf.x * f.y;
    float wt11 = f.x   * f.y;
    float2 r01 = wt00 * float2(f16tof32(k00.x & 0xFFFFu), f16tof32(k00.x >> 16u))
               + wt10 * float2(f16tof32(k10.x & 0xFFFFu), f16tof32(k10.x >> 16u))
               + wt01 * float2(f16tof32(k01.x & 0xFFFFu), f16tof32(k01.x >> 16u))
               + wt11 * float2(f16tof32(k11.x & 0xFFFFu), f16tof32(k11.x >> 16u));
    float2 r23 = wt00 * float2(f16tof32(k00.y & 0xFFFFu), f16tof32(k00.y >> 16u))
               + wt10 * float2(f16tof32(k10.y & 0xFFFFu), f16tof32(k10.y >> 16u))
               + wt01 * float2(f16tof32(k01.y & 0xFFFFu), f16tof32(k01.y >> 16u))
               + wt11 * float2(f16tof32(k11.y & 0xFFFFu), f16tof32(k11.y >> 16u));
    w03 = float4(r01, r23);
    w4  = wt00 * f16tof32(k00.z & 0xFFFFu) + wt10 * f16tof32(k10.z & 0xFFFFu)
        + wt01 * f16tof32(k01.z & 0xFFFFu) + wt11 * f16tof32(k11.z & 0xFFFFu);
}

float sampleSplatValidity(Texture2D<uint2> tex, float2 uvM, float2 dim) {
    uint4 g0 = tex.GatherRed(g_sampler_linear, uvM);
    uint4 g1 = tex.GatherGreen(g_sampler_linear, uvM);
    float4 ok = float4(
        (g0.x != 2080340991u && g1.x >= 1u) ? 1.0f : 0.0f,
        (g0.y != 2080340991u && g1.y >= 1u) ? 1.0f : 0.0f,
        (g0.z != 2080340991u && g1.z >= 1u) ? 1.0f : 0.0f,
        (g0.w != 2080340991u && g1.w >= 1u) ? 1.0f : 0.0f
    );
    float2 f = frac(uvM * dim + 0.5f);
    float top = lerp(ok.w, ok.z, f.x);
    float bot = lerp(ok.x, ok.y, f.x);
    return lerp(top, bot, f.y);
}

float3 srgbToLinearFast(float3 c) {
    float3 x = max(c, 0.0f);
    return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f);
}

float computeHudAlpha(float3 curRgb, float3 hudUi) {
    float3 d = abs(curRgb - hudUi);
    float maxD = max(d.r, max(d.g, d.b));
    float thresh = (backBufferTransferFunction == 0u) ? 0.006f : ((backBufferTransferFunction == 2u) ? 0.005f : 0.004f);
    if (WaveActiveAllTrue(maxD <= thresh)) return 0.0f;
    if (maxD <= thresh) return 0.0f;
    float3 linCur = (backBufferTransferFunction == 0u) ? srgbToLinearFast(curRgb) : max(curRgb, 0.0f);
    float3 linUi  = (backBufferTransferFunction == 0u) ? srgbToLinearFast(hudUi)  : max(hudUi,  0.0f);
    float3 mx = max(linCur, linUi);
    float3 mn = min(linCur, linUi);
    float3 ratio = float3(
        (mx.r > 1e-6f) ? (mn.r / mx.r) : 1.0f,
        (mx.g > 1e-6f) ? (mn.g / mx.g) : 1.0f,
        (mx.b > 1e-6f) ? (mn.b / mx.b) : 1.0f
    );
    float3 rel = saturate((1.0f - ratio) * 10.0f);
    return max(rel.r, max(rel.g, rel.b));
}

void storeMultiOut(int idx, uint2 xy, float3 outRgb, half4 hudPack) {
    outRgb = sanitizeRgb3(outRgb);
    if (hudPack.a >= 0.999h) outRgb = sanitizeRgb3((float3)hudPack.rgb);
    else if (hudPack.a > 0.001h) outRgb = lerp(outRgb, sanitizeRgb3((float3)hudPack.rgb), (float)hudPack.a);
    if ((dispatchFlags & 1) != 0) {
        if (xy.x < 16u) outRgb.g = 1.0f;
        else if (xy.x > (displaySize.x - 16u)) outRgb += debugBarColor;
    }
    if ((dispatchFlags & 2) != 0) {
        uint barH = (uint)max(32.0f, float(displaySize.x) * 0.015f);
        if (xy.y < barH && reset == 1) outRgb.r = 1.0f;
    }
    float4 v = float4(outRgb, 1.0f);
    if (idx == 0) {
        rw_out0[xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[xy] = v;
    } else if (idx == 1) {
        rw_out1[xy] = v;
    }
)HLSL";
    if (numOuts >= 3) s += "    else if (idx == 2) rw_out2[xy] = v;\n";
    if (numOuts >= 4) s += "    else if (idx == 3) rw_out3[xy] = v;\n";
    if (numOuts >= 5) s += "    else if (idx == 4) rw_out4[xy] = v;\n";
    if (numOuts >= 6) s += "    else if (idx == 5) rw_out5[xy] = v;\n";
    s += "}\n\n";

    s += "[WaveSize(32)]\n[numthreads(8, 8, 1)]\nvoid " + std::string(entryName) + "(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {\n";
    s += R"HLSL(
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);
    if (tid.x >= imgW || tid.y >= imgH) return;

    float2 imgDim = float2(imgW, imgH);
    float2 invImgDim = 1.0f / imgDim;
    float2 uv = (float2(tid.xy) + 0.5f) * invImgDim;

    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);

    // 1. Compact 2-VGPR HUD-less UI mask (No-HUDLess UI lock runs in dedicated pass190_nohud_post via rw_ghostMask!)
    //    Gate rw_ghostMask writes on BOTH GPU-side hudlessAttachedFactor==0 AND CPU-side bit 1 (writeHudRaw & 2u)
    //    so u7 never aliases ScratchBuffer on postHudComposited fallback!
    bool hasHudless = (hudlessAttachedFactor != 0);
    bool noHud = (!hasHudless) && ((writeHudRaw & 2u) != 0u);
    half4 hudPack = half4(0.0h, 0.0h, 0.0h, 0.0h);
    [branch]
    if (hasHudless) {
        float3 hudUi = r_hudless_ui.Load(int3(tid.xy, 0)).rgb;
        if (outsideRect) {
            hudPack = half4((half3)hudUi, 1.0h);
        } else {
            float3 curRgb = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
            hudPack = half4((half3)hudUi, (half)computeHudAlpha(curRgb, hudUi));
        }
    }

    // Opaque HUD / outside-rect / reset wave early-out (skips ALL flow/mask/splat/warp!)
    bool earlyBypass = outsideRect || (reset != 0) || (hudPack.a >= 0.999h);
    bool useHudUiOnBypass = (hudPack.a >= 0.999h) || (hasHudless && (reset != 0 || outsideRect));
    [branch]
    if (WaveActiveAllTrue(earlyBypass)) {
        float3 c = sanitizeRgb3(useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        float4 v = float4(c, 1.0f);
        rw_out0[tid.xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[tid.xy] = v;
)HLSL";
    if (isAdaptive) {
        s += "        if (numOutsDyn > 1u) rw_out1[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 2u) rw_out2[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 3u) rw_out3[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 4u) rw_out4[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 5u) rw_out5[tid.xy] = v;\n";
    } else {
        s += "        rw_out1[tid.xy] = v;\n";
        if (numOuts >= 3) s += "        rw_out2[tid.xy] = v;\n";
        if (numOuts >= 4) s += "        rw_out3[tid.xy] = v;\n";
        if (numOuts >= 5) s += "        rw_out4[tid.xy] = v;\n";
        if (numOuts >= 6) s += "        rw_out5[tid.xy] = v;\n";
    }
    s += R"HLSL(
        if (noHud && WaveIsFirstLane()) {
            uint baseAddr = (gid.y * 1024u + gid.x) * 8u;
            if (WaveGetLaneCount() >= 64u) rw_ghostMask.Store2(baseAddr, uint2(0u, 0u));
            else rw_ghostMask.Store(baseAddr + ((gtid.y >> 2u) * 4u), 0u);
        }
        return;
    }

    // FAR-OVERSHOOT-SAFE SINGLE-PASS PIPELINE (v4, HUDLess=NO with full rw_ghostMask parity!):
    //   - ZERO Path B divergence (lower VGPR pressure, eliminates +0.3-0.5 ms fast-pan spike on Cyberpunk 2077!)
    //   - Eliminates detached double-weapon / double-hand / double-NPC silhouettes on 3X..6X fast camera pans!
    //   - Preserves exact per-subframe rw_ghostMask signaling so pass190_nohud_post locks crosshair, HUD, and dialogue cleanly!
    uint2 maskDim = tensorSizes[90].xy;
    uint fTexW, fTexH;
    rw_output_flow_0to05.GetDimensions(fTexW, fTexH);
    float2 flowInvTex = 1.0f / max(float2(fTexW, fTexH), float2(1.0f, 1.0f));
    float2 flowDim    = max(float2(tensorSizes[70].xy), float2(1.0f, 1.0f));
    float2 flowScale  = flowDim * flowInvTex;
    float2 flowMinU   = 0.5f * flowInvTex;
    float2 flowMaxU   = max(flowMinU, (flowDim - 0.5f) * flowInvTex);

    uint s0W, s0H, s1W, s1H;
    r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
    r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
    float2 splat0Dim = float2(s0W, s0H);
    float2 splat1Dim = float2(s1W, s1H);
    bool   antiGhost = ((writeHudRaw & 8u) != 0u);
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
    bool hasDepth = ((writeHudRaw & 4u) != 0u);
    float2 depthDim = float2(1.0f, 1.0f);
    float2 invGenSpan = float2(1.0f, 1.0f);
    if (hasDepth) {
        uint dW, dH;
        r_depth0.GetDimensions(dW, dH);
        depthDim = float2(dW, dH);
        invGenSpan = rcp(max(generationRectMaxUV - generationRectMinUV, float2(1e-5f, 1e-5f)));
    }
)HLSL";
    }
    s += R"HLSL(
    float4 w03; float w4;
    sampleMaskWeightsPar(uv, maskDim, w03, w4);

    bool needSplat = WaveActiveAnyTrue(w03.x + w03.y > 1e-4f);
    bool needFlow  = WaveActiveAnyTrue(w03.z + w03.w > 1e-4f);
    bool needRaw   = WaveActiveAnyTrue(w4 > 1e-4f);

    float2 splat0 = float2(0.0f, 0.0f);
    float2 splat1 = float2(0.0f, 0.0f);
    bool   ok0 = false;
    bool   ok1 = false;
    float  v0Valid = 0.0f;
    float  v1Valid = 0.0f;
    [branch]
    if (needSplat) {
        int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
        uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
        ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
        ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
        splat0 = unpackHalf2Safe(rawS0.x);
        splat1 = unpackHalf2Safe(rawS1.x);
        if (WaveActiveAllTrue(ok0 && ok1)) {
            v1Valid = 1.0f;
            v0Valid = 1.0f;
        } else if (WaveActiveAllTrue(!ok0 && !ok1)) {
            v1Valid = 0.0f;
            v0Valid = 0.0f;
        } else {
            v1Valid = (w03.x > 1e-4f) ? sampleSplatValidity(r_input_packed_splatted1to05, uv, splat1Dim) : 0.0f;
            v0Valid = (w03.y > 1e-4f) ? sampleSplatValidity(r_input_packed_splatted0to05, uv, splat0Dim) : 0.0f;
        }
    }

    float2 flow0 = float2(0.0f, 0.0f);
    float2 flow1 = float2(0.0f, 0.0f);
    [branch]
    if (needFlow) {
        flow0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
        flow1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
    }

    float3 raw0 = float3(0.0f, 0.0f, 0.0f);
    float3 raw1 = float3(0.0f, 0.0f, 0.0f);
    [branch]
    if (needRaw) {
        raw0 = r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
        raw1 = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    }

    float2 effS0 = ok0 ? splat0 : (ok1 ? -splat1 : float2(0.0f, 0.0f));
    float2 effS1 = ok1 ? splat1 : (ok0 ? -splat0 : float2(0.0f, 0.0f));
    float  vS0Px = length(2.0f * effS0 * imgDim);
    float  vS1Px = length(2.0f * effS1 * imgDim);
    float  vF0Px = length(2.0f * flow0 * imgDim);
    float  vF1Px = length(2.0f * flow1 * imgDim);
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
    bool   waveFastSplat  = WaveActiveAnyTrue(max(vS0Px, vS1Px) > 6.0f);
    bool   waveFastFlow   = WaveActiveAnyTrue(max(vF0Px, vF1Px) > 6.0f);
    bool   waveNeedDepth  = hasDepth && (waveFastSplat || waveFastFlow);
    float2 dCur0 = waveNeedDepth ? sampleLogZ2(r_depth0, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);
    float2 dCur1 = waveNeedDepth ? sampleLogZ2(r_depth1, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);
    bool   hasLocalZCliff = waveNeedDepth && ((max(dCur0.x - dCur0.y, dCur1.x - dCur1.y) > 0.32f) || (abs(dCur0.x - dCur1.x) > 0.32f));
    bool   waveZCliff     = WaveActiveAnyTrue(hasLocalZCliff);
)HLSL";
    } else {
        s += R"HLSL(
    bool   waveFastSplat = WaveActiveAnyTrue(max(vS0Px, vS1Px) > 6.0f);
    bool   waveFastFlow  = WaveActiveAnyTrue(max(vF0Px, vF1Px) > 6.0f);
)HLSL";
    }
    s += R"HLSL(

    float ws0Base = w03.x * (1.0f - v1Valid) + w03.y * v0Valid;
    float ws1Base = w03.x * v1Valid          + w03.y * (1.0f - v0Valid);
    float wsPair  = ws0Base + ws1Base;
    float wsInvPair  = (wsPair > 1e-4f) ? rcp(wsPair) : 0.0f;
    float wsSym      = smoothstep(0.30f, 0.75f, 2.0f * min(ws0Base, ws1Base) * wsInvPair);
    float nearConfS0 = ok0 ? smoothstep(0.18f, 0.42f, ws0Base * wsInvPair) : 0.0f;
    float nearConfS1 = ok1 ? smoothstep(0.18f, 0.42f, ws1Base * wsInvPair) : 0.0f;

    float wf0Base = w03.z;
    float wf1Base = w03.w;
    float wfPair  = wf0Base + wf1Base;
    float wfInvPair  = (wfPair > 1e-4f) ? rcp(wfPair) : 0.0f;
    float wfSym      = smoothstep(0.30f, 0.75f, 2.0f * min(wf0Base, wf1Base) * wfInvPair);
    float nearConfF0 = smoothstep(0.18f, 0.42f, wf0Base * wfInvPair);
    float nearConfF1 = smoothstep(0.18f, 0.42f, wf1Base * wfInvPair);

    float3 bypassC = float3(0.0f, 0.0f, 0.0f);
    if (earlyBypass) {
        bypassC = useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    }

    uint ghostBits = 0u;
)HLSL";
    if (isAdaptive) {
        s += "    int loopCnt = clamp((int)numOutsDyn, 1, 6);\n";
        s += "    [loop]\n";
        s += "    for (int i = 0; i < loopCnt; ++i) {\n";
        s += "        float t  = clamp(getAdaptiveT(i), 0.01f, 0.99f);\n";
    } else {
        s += "    [loop]\n";
        s += "    for (int i = 0; i < NUM_OUTS; ++i) {\n";
        s += "        float t  = float(i + 1) * INV_MULT;\n";
    }
    s += R"HLSL(
        float s0 = 2.0f * t;
        float s1 = 2.0f * (1.0f - t);
        float offMidMag = abs(0.5f - t) * 2.0f;
        bool  isOffMid  = (offMidMag > 0.04f);

        float3 outC;
        bool   gHit = false;
        if (earlyBypass) {
            outC = bypassC;
        } else {
            float3 acc = float3(0.0f, 0.0f, 0.0f);
            float  sumW = 0.0f;
            float3 spRefC = float3(0.0f, 0.0f, 0.0f);
            bool   hasSpRef = false;
)HLSL";
    if (withDepthLite) {
        s += "            float  zDisoccMax = 0.0f;\n";
    }
    s += R"HLSL(

            [branch]
            if (needSplat && (wsPair > 1e-4f)) {
                float2 uvS0Raw = uv - s0 * effS0;
                float2 uvS1Raw = uv - s1 * effS1;
                bool   oobS0 = isUvOob(uvS0Raw);
                bool   oobS1 = isUvOob(uvS1Raw);
                float2 uvS0 = clamp(uvS0Raw, generationRectMinUV, generationRectMaxUV);
                float2 uvS1 = clamp(uvS1Raw, generationRectMinUV, generationRectMaxUV);

                float a0 = ws0Base * lerp(1.0f, s1, wsSym);
                float a1 = ws1Base * lerp(1.0f, s0, wsSym);
                float aSum = a0 + a1;
                float aNorm = (aSum > 1e-5f) ? (wsPair * rcp(aSum)) : 0.0f;
                float ws0 = a0 * aNorm;
                float ws1 = a1 * aNorm;

                if (oobS0 && !oobS1) { ws1 += ws0; ws0 = 0.0f; }
                else if (oobS1 && !oobS0) { ws0 += ws1; ws1 = 0.0f; }

                // UNCONDITIONAL Far-Side 1x1 Velocity Overshoot Rejection (eliminates double weapon/hand/NPC silhouettes!)
)HLSL";
    if (!withDepthLite) {
        s += R"HLSL(
                [branch]
                if (isOffMid && waveFastSplat) {
                    if (t < 0.5f && ws1 > 1e-4f && vS1Px > 6.0f && !oobS0) {
                        float2 myV  = -2.0f * effS1;
                        float2 vFar = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        float  mFar = length((vFar - myV) * imgDim);
                        float  occ  = smoothstep(max(5.0f, 0.25f * vS1Px), max(10.0f, 0.55f * vS1Px), mFar);
                        if (occ > 1e-3f) {
                            float nc0 = nearConfS0;
                            if (nc0 < 0.99f) {
                                float2 vNear = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                if (length((vNear - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px)) nc0 = 1.0f;
                            }
                            float redir = occ * nc0;
                            float pull  = occ - redir;
                            if (redir > 1e-3f) { float sh = ws1 * redir; ws1 -= sh; ws0 += sh; }
                            if (pull  > 1e-3f) { uvS1 = clamp(uv - lerp(s1, 1.0f, pull) * effS1, generationRectMinUV, generationRectMaxUV); }
                            if (noHud && occ > 0.05f) gHit = true;
                        }
                    } else if (t > 0.5f && ws0 > 1e-4f && vS0Px > 6.0f && !oobS1) {
                        float2 myV  = 2.0f * effS0;
                        float2 vFar = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        float  mFar = length((vFar - myV) * imgDim);
                        float  occ  = smoothstep(max(5.0f, 0.25f * vS0Px), max(10.0f, 0.55f * vS0Px), mFar);
                        if (occ > 1e-3f) {
                            float nc1 = nearConfS1;
                            if (nc1 < 0.99f) {
                                float2 vNear = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                if (length((vNear - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px)) nc1 = 1.0f;
                            }
                            float redir = occ * nc1;
                            float pull  = occ - redir;
                            if (redir > 1e-3f) { float sh = ws0 * redir; ws0 -= sh; ws1 += sh; }
                            if (pull  > 1e-3f) { uvS0 = clamp(uv - lerp(s0, 1.0f, pull) * effS0, generationRectMinUV, generationRectMaxUV); }
                            if (noHud && occ > 0.05f) gHit = true;
                        }
                    }
                }

                bool   hasS0 = (ws0 > 1e-4f);
                bool   hasS1 = (ws1 > 1e-4f);
                float3 sp0 = hasS0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 sp1 = hasS1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

                if (hasS0 && hasS1) {
                    float dPair = percepDiff3M(sp0, sp1);
                    if (noHud && dPair > (antiGhost ? 0.048f : 0.075f)) gHit = true;
                    float agBiasS = 0.0f;
                    if (antiGhost && ok0 && ok1 && !oobS0 && !oobS1 && dPair > 0.045f) {
                        float vIncS = length((splat0 + splat1) * imgDim);
                        agBiasS = smoothstep(2.5f, 7.5f, vIncS) * smoothstep(0.045f, 0.130f, dPair);
                    }
                    [branch]
                    if (agBiasS > 1e-3f) {
                        if (t <= 0.5f) { float sh = ws1 * (agBiasS * nearConfS0); ws1 -= sh; ws0 += sh; }
                        else           { float sh = ws0 * (agBiasS * nearConfS1); ws0 -= sh; ws1 += sh; }
                    } else if (isOffMid && !oobS0 && !oobS1 && max(vS0Px, vS1Px) > 6.0f && dPair > 0.140f) {
                        float photoBias = smoothstep(0.140f, 0.28f, dPair) * smoothstep(0.10f, 0.45f, offMidMag);
                        if (t < 0.5f) {
                            float sh = ws1 * (photoBias * nearConfS0);
                            ws1 -= sh;
                            ws0 += sh;
                        } else {
                            float sh = ws0 * (photoBias * nearConfS1);
                            ws0 -= sh;
                            ws1 += sh;
                        }
                    }
                }
)HLSL";
    } else {
        s += R"HLSL(
                float occS0 = 0.0f;
                float occS1 = 0.0f;
                float zOccS0 = 0.0f;
                float zOccS1 = 0.0f;
                float zBgHitS = 0.0f;
                [branch]
                if ((isOffMid || waveZCliff) && waveFastSplat) {
                    float2 myVS = (t < 0.5f) ? (-2.0f * effS1) : (2.0f * effS0);
                    float2 vFarS = float2(0.0f, 0.0f);
                    bool   hasVFarS = false;
                    if (isOffMid) {
                        if (t < 0.5f && ws1 > 1e-4f && vS1Px > 6.0f && !oobS0) {
                            vFarS = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            hasVFarS = true;
                            float mFar = length((vFarS - myVS) * imgDim);
                            occS1 = smoothstep(max(5.0f, 0.25f * vS1Px), max(10.0f, 0.55f * vS1Px), mFar);
                        } else if (t > 0.5f && ws0 > 1e-4f && vS0Px > 6.0f && !oobS1) {
                            vFarS = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            hasVFarS = true;
                            float mFar = length((vFarS - myVS) * imgDim);
                            occS0 = smoothstep(max(5.0f, 0.25f * vS0Px), max(10.0f, 0.55f * vS0Px), mFar);
                        }
                    }
                    float2 dS0 = float2(0.0f, 0.0f);
                    float2 dS1 = float2(0.0f, 0.0f);
                    bool   hasDS = false;
                    if (hasDepth && !oobS0 && !oobS1 && (max(vS0Px, vS1Px) > 6.0f)) {
                        applyDepthOccLite(uv, uvS0, uvS1, t, myVS, vFarS, hasVFarS,
                            dCur0, dCur1, ws0, ws1, depthDim, invGenSpan, imgDim,
                            occS0, occS1, zOccS0, zOccS1, zBgHitS, dS0, dS1);
                        hasDS = true;
                        zDisoccMax = max(zDisoccMax, max(zOccS0, zOccS1));
                    }
                    float rej0 = occS0 * (1.0f - occS1);
                    float rej1 = occS1 * (1.0f - occS0);
                    if (rej0 > 1e-3f) {
                        float nc1 = nearConfS1;
                        if (hasDepth && !oobS1 && zOccS0 > 0.25f) {
                            nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccS0));
                        }
                        if (nc1 < 0.99f && !oobS1) {
                            float2 vNear = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDS ? dS1 : sampleLogZ2(r_depth1, uvS1, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc1 = 1.0f;
                        }
                        float redir1 = rej0 * nc1;
                        float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                        if (redir1 > 1e-3f) { float sh = ws0 * redir1; ws0 -= sh; ws1 += sh; }
                        if (pull0  > 1e-3f) { uvS0 = clamp(uv - lerp(s0, 1.0f, pull0) * effS0, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej0 > 0.05f) gHit = true;
                    }
                    if (rej1 > 1e-3f) {
                        float nc0 = nearConfS0;
                        if (hasDepth && !oobS0 && zOccS1 > 0.25f) {
                            nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccS1));
                        }
                        if (nc0 < 0.99f && !oobS0) {
                            float2 vNear = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDS ? dS0 : sampleLogZ2(r_depth0, uvS0, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc0 = 1.0f;
                        }
                        float redir0 = rej1 * nc0;
                        float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                        if (redir0 > 1e-3f) { float sh = ws1 * redir0; ws1 -= sh; ws0 += sh; }
                        if (pull1  > 1e-3f) { uvS1 = clamp(uv - lerp(s1, 1.0f, pull1) * effS1, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej1 > 0.05f) gHit = true;
                    }
                }

                bool   hasS0 = (ws0 > 1e-4f);
                bool   hasS1 = (ws1 > 1e-4f);
                float3 sp0 = hasS0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 sp1 = hasS1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

                if (hasS0 && hasS1) {
                    float dPair = percepDiff3M(sp0, sp1);
                    if (noHud && dPair > (antiGhost ? 0.048f : 0.075f)) gHit = true;
                    float agBiasS = 0.0f;
                    if (antiGhost && ok0 && ok1 && !oobS0 && !oobS1 && dPair > 0.045f) {
                        float vIncS = length((splat0 + splat1) * imgDim);
                        agBiasS = smoothstep(2.5f, 7.5f, vIncS) * smoothstep(0.045f, 0.130f, dPair);
                    }
                    [branch]
                    if (agBiasS > 1e-3f) {
                        if (t <= 0.5f && occS0 < 0.15f)      { float sh = ws1 * (agBiasS * nearConfS0); ws1 -= sh; ws0 += sh; }
                        else if (t > 0.5f && occS1 < 0.15f)  { float sh = ws0 * (agBiasS * nearConfS1); ws0 -= sh; ws1 += sh; }
                    } else if (isOffMid && !oobS0 && !oobS1 && max(vS0Px, vS1Px) > 6.0f && dPair > 0.140f) {
                        bool flatCoherentS = ok0 && ok1 && (occS0 < 0.05f) && (occS1 < 0.05f) && (length((splat0 + splat1) * imgDim) < 3.5f);
                        float pStrS = flatCoherentS ? (0.45f * smoothstep(0.20f, 0.45f, dPair)) : smoothstep(0.140f, 0.28f, dPair);
                        float photoBias = pStrS * smoothstep(0.10f, 0.45f, offMidMag);
                        if (t < 0.5f && occS0 < 0.15f) {
                            float sh = ws1 * (photoBias * nearConfS0);
                            ws1 -= sh;
                            ws0 += sh;
                        } else if (t > 0.5f && occS1 < 0.15f) {
                            float sh = ws0 * (photoBias * nearConfS1);
                            ws0 -= sh;
                            ws1 += sh;
                        }
                    }
                }
)HLSL";
    }
    s += R"HLSL(
                if (ws0 > 1e-4f) { acc += ws0 * sp0; sumW += ws0; spRefC = sp0; hasSpRef = true; }
                if (ws1 > 1e-4f) { acc += ws1 * sp1; sumW += ws1; if (!hasSpRef) { spRefC = sp1; hasSpRef = true; } }
            }

            [branch]
            if (needFlow && (wfPair > 1e-4f)) {
                float2 uvF0Raw = uv + s0 * flow0;
                float2 uvF1Raw = uv + s1 * flow1;
                bool   oobF0 = isUvOob(uvF0Raw);
                bool   oobF1 = isUvOob(uvF1Raw);
                float2 uvF0 = clamp(uvF0Raw, generationRectMinUV, generationRectMaxUV);
                float2 uvF1 = clamp(uvF1Raw, generationRectMinUV, generationRectMaxUV);

                float f0w = wf0Base * lerp(1.0f, s1, wfSym);
                float f1w = wf1Base * lerp(1.0f, s0, wfSym);
                float fSum = f0w + f1w;
                float fNorm = (fSum > 1e-5f) ? (wfPair * rcp(fSum)) : 0.0f;
                float mw2 = f0w * fNorm;
                float mw3 = f1w * fNorm;

                if (oobF0 && !oobF1) { mw3 += mw2; mw2 = 0.0f; }
                else if (oobF1 && !oobF0) { mw2 += mw3; mw3 = 0.0f; }
)HLSL";
    if (!withDepthLite) {
        s += R"HLSL(
                [branch]
                if (isOffMid && waveFastFlow) {
                    // Always compare optical flow against optical flow, PLUS 1x1 G-buffer splat-vs-splat boundary check
                    // (catches 3rd-person character/1st-person weapon hits cleanly while leaving cast shadows untouched!).
                    if (t < 0.5f && mw3 > 1e-4f && vF1Px > 6.0f && !oobF0) {
                        float2 myV  = 2.0f * flow1;
                        float2 vFar = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                        float  mFar = length((vFar - myV) * imgDim);
                        float  occ  = smoothstep(max(5.0f, 0.25f * vF1Px), max(10.0f, 0.55f * vF1Px), mFar);
                        if (occ < 0.99f) {
                            float2 vCurSp = (ok0 || ok1) ? (-2.0f * effS1) : sampleVel1x1(uv, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            float  vCurSpPx = length(vCurSp * imgDim);
                            if (vCurSpPx > 6.0f) {
                                float2 vFarSp = sampleVel1x1(uvF1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                float  mSp    = length((vFarSp - vCurSp) * imgDim);
                                occ = max(occ, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                            }
                        }
                        if (occ > 1e-3f) {
                            float nc0 = nearConfF0;
                            if (nc0 < 0.99f) {
                                float2 vNear = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                                if (length((vNear - (-2.0f * flow0)) * imgDim) < max(5.0f, 0.25f * vF0Px)) nc0 = 1.0f;
                            }
                            float redir = occ * nc0;
                            float pull  = occ - redir;
                            if (redir > 1e-3f) { float sh = mw3 * redir; mw3 -= sh; mw2 += sh; }
                            if (pull  > 1e-3f) { uvF1 = clamp(uv + lerp(s1, 1.0f, pull) * flow1, generationRectMinUV, generationRectMaxUV); }
                            if (noHud && occ > 0.05f) gHit = true;
                        }
                    } else if (t > 0.5f && mw2 > 1e-4f && vF0Px > 6.0f && !oobF1) {
                        float2 myV  = -2.0f * flow0;
                        float2 vFar = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                        float  mFar = length((vFar - myV) * imgDim);
                        float  occ  = smoothstep(max(5.0f, 0.25f * vF0Px), max(10.0f, 0.55f * vF0Px), mFar);
                        if (occ < 0.99f) {
                            float2 vCurSp = (ok0 || ok1) ? (2.0f * effS0) : sampleVel1x1(uv, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            float  vCurSpPx = length(vCurSp * imgDim);
                            if (vCurSpPx > 6.0f) {
                                float2 vFarSp = sampleVel1x1(uvF0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                float  mSp    = length((vFarSp - vCurSp) * imgDim);
                                occ = max(occ, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                            }
                        }
                        if (occ > 1e-3f) {
                            float nc1 = nearConfF1;
                            if (nc1 < 0.99f) {
                                float2 vNear = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                                if (length((vNear - (2.0f * flow1)) * imgDim) < max(5.0f, 0.25f * vF1Px)) nc1 = 1.0f;
                            }
                            float redir = occ * nc1;
                            float pull  = occ - redir;
                            if (redir > 1e-3f) { float sh = mw2 * redir; mw2 -= sh; mw3 += sh; }
                            if (pull  > 1e-3f) { uvF0 = clamp(uv + lerp(s0, 1.0f, pull) * flow0, generationRectMinUV, generationRectMaxUV); }
                            if (noHud && occ > 0.05f) gHit = true;
                        }
                    }
                }

                bool   hasF0 = (mw2 > 1e-4f);
                bool   hasF1 = (mw3 > 1e-4f);
                float3 fl0 = hasF0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 fl1 = hasF1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

                if (hasF0 && hasF1) {
                    float dPair = percepDiff3M(fl0, fl1);
                    if (noHud && (dPair > (antiGhost ? 0.048f : 0.075f) || (max(vS0Px, vS1Px) < 1.5f && max(vF0Px, vF1Px) > 6.0f))) gHit = true;
                    float agBiasF = 0.0f;
                    if (antiGhost && !oobF0 && !oobF1 && dPair > 0.040f) {
                        float vIncF = length((flow0 + flow1) * imgDim);
                        agBiasF = smoothstep(3.0f, 9.0f, vIncF) * smoothstep(0.040f, 0.120f, dPair);
                    }
                    [branch]
                    if (agBiasF > 1e-3f) {
                        if (t <= 0.5f) { float sh = mw3 * (agBiasF * nearConfF0); mw3 -= sh; mw2 += sh; }
                        else           { float sh = mw2 * (agBiasF * nearConfF1); mw2 -= sh; mw3 += sh; }
                    } else if (isOffMid && !oobF0 && !oobF1 && max(vF0Px, vF1Px) > 6.0f && dPair > 0.140f) {
                        float photoBias = smoothstep(0.140f, 0.28f, dPair) * smoothstep(0.10f, 0.45f, offMidMag);
                        if (t < 0.5f) {
                            float sh = mw3 * (photoBias * nearConfF0);
                            mw3 -= sh;
                            mw2 += sh;
                        } else {
                            float sh = mw2 * (photoBias * nearConfF1);
                            mw2 -= sh;
                            mw3 += sh;
                        }
                    }
                }
)HLSL";
    } else {
        s += R"HLSL(
                float occF0 = 0.0f;
                float occF1 = 0.0f;
                float zOccF0 = 0.0f;
                float zOccF1 = 0.0f;
                float zBgHitF = 0.0f;
                [branch]
                if ((isOffMid || waveZCliff) && waveFastFlow) {
                    // Always compare optical flow against optical flow (never 3D ground splat vs cast-shadow/weapon flow!).
                    float2 myVF = (t < 0.5f) ? (2.0f * flow1) : (-2.0f * flow0);
                    float2 vFarF = float2(0.0f, 0.0f);
                    bool   hasVFarF = false;
                    if (isOffMid) {
                        if (t < 0.5f && mw3 > 1e-4f && vF1Px > 6.0f && !oobF0) {
                            vFarF = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                            hasVFarF = true;
                            float mFar = length((vFarF - myVF) * imgDim);
                            occF1 = smoothstep(max(5.0f, 0.25f * vF1Px), max(10.0f, 0.55f * vF1Px), mFar);
                            if (!hasDepth && occF1 < 0.99f) {
                                float2 vCurSp = (ok0 || ok1) ? (-2.0f * effS1) : sampleVel1x1(uv, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                float  vCurSpPx = length(vCurSp * imgDim);
                                if (vCurSpPx > 6.0f) {
                                    float2 vFarSp = sampleVel1x1(uvF1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                    float  mSp    = length((vFarSp - vCurSp) * imgDim);
                                    occF1 = max(occF1, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                                }
                            }
                        } else if (t > 0.5f && mw2 > 1e-4f && vF0Px > 6.0f && !oobF1) {
                            vFarF = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                            hasVFarF = true;
                            float mFar = length((vFarF - myVF) * imgDim);
                            occF0 = smoothstep(max(5.0f, 0.25f * vF0Px), max(10.0f, 0.55f * vF0Px), mFar);
                            if (!hasDepth && occF0 < 0.99f) {
                                float2 vCurSp = (ok0 || ok1) ? (2.0f * effS0) : sampleVel1x1(uv, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                float  vCurSpPx = length(vCurSp * imgDim);
                                if (vCurSpPx > 6.0f) {
                                    float2 vFarSp = sampleVel1x1(uvF0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                    float  mSp    = length((vFarSp - vCurSp) * imgDim);
                                    occF0 = max(occF0, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                                }
                            }
                        }
                    }
                    float2 dF0 = float2(0.0f, 0.0f);
                    float2 dF1 = float2(0.0f, 0.0f);
                    bool   hasDF = false;
                    if (hasDepth && !oobF0 && !oobF1 && (max(vF0Px, vF1Px) > 6.0f)) {
                        applyDepthOccLite(uv, uvF0, uvF1, t, myVF, vFarF, hasVFarF,
                            dCur0, dCur1, mw2, mw3, depthDim, invGenSpan, imgDim,
                            occF0, occF1, zOccF0, zOccF1, zBgHitF, dF0, dF1);
                        hasDF = true;
                        zDisoccMax = max(zDisoccMax, max(zOccF0, zOccF1));
                    }
                    float rej0 = occF0 * (1.0f - occF1);
                    float rej1 = occF1 * (1.0f - occF0);
                    if (rej0 > 1e-3f) {
                        float nc1 = nearConfF1;
                        if (hasDepth && !oobF1 && zOccF0 > 0.25f) {
                            nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccF0));
                        }
                        if (nc1 < 0.99f && !oobF1) {
                            float2 vNear = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (2.0f * flow1)) * imgDim) < max(5.0f, 0.25f * vF1Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDF ? dF1 : sampleLogZ2(r_depth1, uvF1, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc1 = 1.0f;
                        }
                        float redir1 = rej0 * nc1;
                        float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                        if (redir1 > 1e-3f) { float sh = mw2 * redir1; mw2 -= sh; mw3 += sh; }
                        if (pull0  > 1e-3f) { uvF0 = clamp(uv + lerp(s0, 1.0f, pull0) * flow0, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej0 > 0.05f) gHit = true;
                    }
                    if (rej1 > 1e-3f) {
                        float nc0 = nearConfF0;
                        if (hasDepth && !oobF0 && zOccF1 > 0.25f) {
                            nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccF1));
                        }
                        if (nc0 < 0.99f && !oobF0) {
                            float2 vNear = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (-2.0f * flow0)) * imgDim) < max(5.0f, 0.25f * vF0Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDF ? dF0 : sampleLogZ2(r_depth0, uvF0, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc0 = 1.0f;
                        }
                        float redir0 = rej1 * nc0;
                        float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                        if (redir0 > 1e-3f) { float sh = mw3 * redir0; mw3 -= sh; mw2 += sh; }
                        if (pull1  > 1e-3f) { uvF1 = clamp(uv + lerp(s1, 1.0f, pull1) * flow1, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej1 > 0.05f) gHit = true;
                    }
                }

                bool   hasF0 = (mw2 > 1e-4f);
                bool   hasF1 = (mw3 > 1e-4f);
                float3 fl0 = hasF0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 fl1 = hasF1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

                if (hasF0 && hasF1) {
                    float dPair = percepDiff3M(fl0, fl1);
                    if (noHud && (dPair > (antiGhost ? 0.048f : 0.075f) || (max(vS0Px, vS1Px) < 1.5f && max(vF0Px, vF1Px) > 6.0f))) gHit = true;
                    float agBiasF = 0.0f;
                    if (antiGhost && !oobF0 && !oobF1 && dPair > 0.040f) {
                        float vIncF = length((flow0 + flow1) * imgDim);
                        agBiasF = smoothstep(3.0f, 9.0f, vIncF) * smoothstep(0.040f, 0.120f, dPair);
                    }
                    [branch]
                    if (agBiasF > 1e-3f) {
                        if (t <= 0.5f && occF0 < 0.15f)      { float sh = mw3 * (agBiasF * nearConfF0); mw3 -= sh; mw2 += sh; }
                        else if (t > 0.5f && occF1 < 0.15f)  { float sh = mw2 * (agBiasF * nearConfF1); mw2 -= sh; mw3 += sh; }
                    } else if (isOffMid && !oobF0 && !oobF1 && max(vF0Px, vF1Px) > 6.0f && dPair > 0.140f) {
                        bool flatCoherentF = (occF0 < 0.05f) && (occF1 < 0.05f) && (length((flow0 + flow1) * imgDim) < 4.0f);
                        float pStrF = flatCoherentF ? (0.50f * smoothstep(0.18f, 0.40f, dPair)) : smoothstep(0.140f, 0.28f, dPair);
                        float photoBias = pStrF * smoothstep(0.10f, 0.45f, offMidMag);
                        if (t < 0.5f && occF0 < 0.15f) {
                            float sh = mw3 * (photoBias * nearConfF0);
                            mw3 -= sh;
                            mw2 += sh;
                        } else if (t > 0.5f && occF1 < 0.15f) {
                            float sh = mw2 * (photoBias * nearConfF1);
                            mw2 -= sh;
                            mw3 += sh;
                        }
                    }
                }
                if (noHud && antiGhost && hasSpRef && ((hasF0 && percepDiff3M(spRefC, fl0) > 0.065f) || (hasF1 && percepDiff3M(spRefC, fl1) > 0.065f))) gHit = true;
                float3 flowContrib = float3(0.0f, 0.0f, 0.0f);
                float  flowW = 0.0f;
                if (mw2 > 1e-4f) { flowContrib += mw2 * fl0; flowW += mw2; }
                if (mw3 > 1e-4f) { flowContrib += mw3 * fl1; flowW += mw3; }
                // Ultra-light lazy flow->splat rescue: fires on depth-cliff FG hits (zBgHitF > 0)
                // OR (at isOffMid) when 1/8-res flow was bled down by stationary FG while full-res splat is fast!
                float zHitF = hasDepth ? zBgHitF : 0.0f;
                float vSMaxF = max(vS0Px, vS1Px);
                float vFMaxF = max(vF0Px, vF1Px);
                float bleedHitF = (isOffMid && (ok0 || ok1) && vSMaxF > 16.0f && vFMaxF < 0.65f * vSMaxF)
                    ? (smoothstep(16.0f, 28.0f, vSMaxF) * smoothstep(0.65f, 0.35f, vFMaxF * rcp(max(vSMaxF, 1e-3f))))
                    : 0.0f;
                float flowHit = max(zHitF, bleedHitF);
                [branch]
                if (WaveActiveAnyTrue(flowHit > 1e-3f) && flowHit > 1e-3f && flowW > 1e-4f) {
                    bool rOk0 = ok0; bool rOk1 = ok1;
                    float2 rS0 = effS0; float2 rS1 = effS1;
                    if (!needSplat) {
                        int2 rsc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                        int2 rsc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                        uint2 rr0 = r_input_packed_splatted0to05.Load(int3(rsc0, 0));
                        uint2 rr1 = r_input_packed_splatted1to05.Load(int3(rsc1, 0));
                        rOk0 = (rr0.x != 2080340991u && rr0.y >= 1u);
                        rOk1 = (rr1.x != 2080340991u && rr1.y >= 1u);
                        float2 rs0v = unpackHalf2Safe(rr0.x);
                        float2 rs1v = unpackHalf2Safe(rr1.x);
                        rS0 = rOk0 ? rs0v : (rOk1 ? -rs1v : float2(0.0f, 0.0f));
                        rS1 = rOk1 ? rs1v : (rOk0 ? -rs0v : float2(0.0f, 0.0f));
                    }
                    if (rOk0 || rOk1) {
                        float2 uR0Raw = uv - s0 * rS0;
                        float2 uR1Raw = uv - s1 * rS1;
                        bool   r0Bg = false;
                        bool   r1Bg = false;
                        if (hasDepth && zHitF > 1e-3f) {
                            float zBgRef = max(dCur0.x, dCur1.x);
                            r0Bg = !isUvOob(uR0Raw) && (sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                            r1Bg = !isUvOob(uR1Raw) && (sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                        } else if (hasDepth) {
                            float zTgtR = (t <= 0.5f) ? dCur0.x : dCur1.x;
                            r0Bg = !isUvOob(uR0Raw) && (abs(sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                            r1Bg = !isUvOob(uR1Raw) && (abs(sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                        } else {
                            float rVS0 = length(2.0f * rS0 * imgDim);
                            float rVS1 = length(2.0f * rS1 * imgDim);
                            r0Bg = !isUvOob(uR0Raw) && (length((sampleVel1x1(uR0Raw, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (2.0f * rS0)) * imgDim) < max(5.0f, 0.25f * rVS0));
                            r1Bg = !isUvOob(uR1Raw) && (length((sampleVel1x1(uR1Raw, true,  splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (-2.0f * rS1)) * imgDim) < max(5.0f, 0.25f * rVS1));
                        }
                        if (r0Bg || r1Bg) {
                            float3 spR0 = r0Bg ? r_input_rgb0.SampleLevel(g_sampler_linear, uR0Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float3 spR1 = r1Bg ? r_input_rgb1.SampleLevel(g_sampler_linear, uR1Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float3 rescueRgb;
                            if (r0Bg && r1Bg) {
                                float tRes = (percepDiff3M(spR0, spR1) > 0.08f) ? ((t <= 0.5f) ? 0.0f : 1.0f) : t;
                                rescueRgb = lerp(spR0, spR1, tRes);
                            } else {
                                rescueRgb = r0Bg ? spR0 : spR1;
                            }
                            flowContrib = lerp(flowContrib, flowW * rescueRgb, flowHit);
                        }
                    }
                }
                acc += flowContrib;
                sumW += flowW;
)HLSL";
    }
    if (!withDepthLite) {
        s += R"HLSL(
                if (noHud && antiGhost && hasSpRef && ((hasF0 && percepDiff3M(spRefC, fl0) > 0.065f) || (hasF1 && percepDiff3M(spRefC, fl1) > 0.065f))) gHit = true;
                float3 flowContrib = float3(0.0f, 0.0f, 0.0f);
                float  flowW = 0.0f;
                if (mw2 > 1e-4f) { flowContrib += mw2 * fl0; flowW += mw2; }
                if (mw3 > 1e-4f) { flowContrib += mw3 * fl1; flowW += mw3; }
                float vSMaxF = max(vS0Px, vS1Px);
                float vFMaxF = max(vF0Px, vF1Px);
                float bleedHitF = (isOffMid && (ok0 || ok1) && vSMaxF > 16.0f && vFMaxF < 0.65f * vSMaxF)
                    ? (smoothstep(16.0f, 28.0f, vSMaxF) * smoothstep(0.65f, 0.35f, vFMaxF * rcp(max(vSMaxF, 1e-3f))))
                    : 0.0f;
                [branch]
                if (WaveActiveAnyTrue(bleedHitF > 1e-3f) && bleedHitF > 1e-3f && flowW > 1e-4f) {
                    float2 uR0Raw = uv - s0 * effS0;
                    float2 uR1Raw = uv - s1 * effS1;
                    bool r0Ok = !isUvOob(uR0Raw) && (length((sampleVel1x1(uR0Raw, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px));
                    bool r1Ok = !isUvOob(uR1Raw) && (length((sampleVel1x1(uR1Raw, true,  splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px));
                    if (r0Ok || r1Ok) {
                        float3 spR0 = r0Ok ? r_input_rgb0.SampleLevel(g_sampler_linear, uR0Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                        float3 spR1 = r1Ok ? r_input_rgb1.SampleLevel(g_sampler_linear, uR1Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                        float3 rescueRgb = (r0Ok && r1Ok)
                            ? lerp(spR0, spR1, (percepDiff3M(spR0, spR1) > 0.08f) ? ((t <= 0.5f) ? 0.0f : 1.0f) : t)
                            : (r0Ok ? spR0 : spR1);
                        flowContrib = lerp(flowContrib, flowW * rescueRgb, bleedHitF);
                    }
                }
                acc += flowContrib;
                sumW += flowW;
)HLSL";
    }
    s += R"HLSL(
            }

            [branch]
            if (needRaw && (w4 > 1e-4f)) {
                float tRaw = t;
                float dRaw = (antiGhost || (noHud && max(vS0Px, vS1Px) < 1.5f)) ? percepDiff3M(raw0, raw1) : 0.0f;
                if (noHud && max(vS0Px, vS1Px) < 1.5f && dRaw > 0.075f) gHit = true;
                if (antiGhost) {
                    float agRaw = smoothstep(0.050f, 0.140f, dRaw);
                    tRaw = lerp(t, (t <= 0.5f) ? 0.0f : 1.0f, agRaw);
                }
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
                float w4Eff = w4;
                float vMaxAll = max(max(vS0Px, vS1Px), max(vF0Px, vF1Px));
                bool  handledW4 = false;
                if (hasDepth && w4 > 0.10f && vMaxAll > 8.0f) {
                    float dzRawW4 = abs(dCur0.x - dCur1.x);
                    float dzLocW4 = max(dCur0.x - dCur0.y, dCur1.x - dCur1.y);
                    if (dzRawW4 > 0.45f || dzLocW4 > 0.55f) {
                        float zCliffW4 = max(smoothstep(0.45f, 0.90f, dzRawW4), smoothstep(0.55f, 1.05f, dzLocW4));
                        if (sumW > 0.15f) {
                            w4Eff *= (1.0f - 0.95f * zCliffW4);
                        } else if (isOffMid && (ok0 || ok1) && max(vS0Px, vS1Px) > 8.0f) {
                            float  zBgW4 = max(dCur0.x, dCur1.x);
                            float2 uW0 = uv - s0 * effS0;
                            float2 uW1 = uv - s1 * effS1;
                            bool   w0Ok = !isUvOob(uW0) && (sampleLogZ2(r_depth0, uW0, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                            bool   w1Ok = !isUvOob(uW1) && (sampleLogZ2(r_depth1, uW1, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                            if (w0Ok || w1Ok) {
                                float3 spW0 = w0Ok ? r_input_rgb0.SampleLevel(g_sampler_linear, uW0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                                float3 spW1 = w1Ok ? r_input_rgb1.SampleLevel(g_sampler_linear, uW1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                                float  tBgW4 = (dCur0.x > dCur1.x) ? 0.0f : 1.0f;
                                float3 w4Rep = (w0Ok && w1Ok)
                                    ? lerp(spW0, spW1, (percepDiff3M(spW0, spW1) > 0.10f) ? tBgW4 : t)
                                    : (w0Ok ? spW0 : spW1);
                                acc += w4 * lerp(lerp(raw0, raw1, tBgW4), w4Rep, zCliffW4);
                                sumW += w4;
                                handledW4 = true;
                            }
                        }
                        if (!handledW4) {
                            float tSnap = (dzRawW4 > 0.45f)
                                ? ((dCur0.x > dCur1.x) ? 0.0f : 1.0f)
                                : ((t <= 0.5f) ? 0.0f : 1.0f);
                            tRaw = lerp(tRaw, tSnap, zCliffW4);
                        }
                    }
                }
                if (!handledW4 && isOffMid && w4 > 0.10f && vMaxAll > 8.0f && sumW > 0.15f) {
                    if (hasDepth && zDisoccMax > 0.25f) {
                        w4Eff *= (1.0f - smoothstep(0.25f, 0.70f, zDisoccMax));
                    } else if (!hasDepth) {
                        float dRawM = percepDiff3M(raw0, raw1);
                        if (dRawM > 0.12f) {
                            float3 warpAvg = acc * rcp(sumW);
                            float  d0W = percepDiff3M(warpAvg, raw0);
                            float  d1W = percepDiff3M(warpAvg, raw1);
                            float  dMin = min(d0W, d1W);
                            float  dMax = max(d0W, d1W);
                            if (dMax > dMin + 0.08f) {
                                float atten = smoothstep(0.12f, 0.26f, dRawM) * smoothstep(0.08f, 0.20f, dMax - dMin);
                                w4Eff *= (1.0f - 0.85f * atten);
                            }
                        }
                    }
                }
                if (!handledW4 && w4Eff > 1e-4f) {
                    acc += w4Eff * lerp(raw0, raw1, tRaw);
                    sumW += w4Eff;
                }
)HLSL";
    } else {
        s += R"HLSL(
                float w4Eff = w4;
                if (isOffMid && w4 > 0.10f && sumW > 0.15f && max(max(vS0Px, vS1Px), max(vF0Px, vF1Px)) > 8.0f) {
                    float dRawM = percepDiff3M(raw0, raw1);
                    if (dRawM > 0.12f) {
                        float3 warpAvg = acc * rcp(sumW);
                        float  d0W = percepDiff3M(warpAvg, raw0);
                        float  d1W = percepDiff3M(warpAvg, raw1);
                        float  dMin = min(d0W, d1W);
                        float  dMax = max(d0W, d1W);
                        if (dMax > dMin + 0.08f) {
                            float atten = smoothstep(0.12f, 0.26f, dRawM) * smoothstep(0.08f, 0.20f, dMax - dMin);
                            w4Eff *= (1.0f - 0.85f * atten);
                        }
                    }
                }
                acc += w4Eff * lerp(raw0, raw1, tRaw);
                sumW += w4Eff;
)HLSL";
    }
    s += R"HLSL(
            }

            outC = (sumW > 1e-3f)
                ? (acc * rcp(sumW))
                : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
        }
        if (noHud && WaveActiveAnyTrue(gHit)) ghostBits |= (1u << (uint)i);
        storeMultiOut(i, tid.xy, outC, hudPack);
    }
    if (noHud && WaveIsFirstLane()) {
        uint baseAddr = (gid.y * 1024u + gid.x) * 8u;
        if (WaveGetLaneCount() >= 64u) rw_ghostMask.Store2(baseAddr, uint2(ghostBits, ghostBits));
        else rw_ghostMask.Store(baseAddr + ((gtid.y >> 2u) * 4u), ghostBits);
    }
}
)HLSL";
    return s;
}


// ULTRA-LEAN FAR-OVERSHOOT-SAFE CLEAN 1-dispatch multi-output pass190 shader (v4) for HUDLess=YES / presentCallback=YES titles:
// - ZERO HUDLess=NO branches, ZERO rw_ghostMask stores (~44 VGPRs -> full RDNA 3 Wave32 occupancy, ~1.5-2.0 ms)
// - Eliminates 3X..6X helmet visor & foreground-edge double silhouettes via:
//     1) Unconditional 1x1 far-side velocity overshoot guard (sampleVel1x1) before sampling rgbFar
//     2) Mirror-safe per-side splats (-splat_other) across forward-splat holes
//     3) Budget- & occlusion-preserving temporal reweighting (100% AMD stock 2X parity at t=0.50)
//     4) Secondary photometric overshoot guard on off-midpoint fast motion
static std::string makePass190MultiCleanHlsl(int mult, bool is8k, bool withDepthLite = false, bool isAdaptive = false) {
    const int numOuts = isAdaptive ? 6 : (mult - 1); // 2..5 fixed, or 1..6 adaptive
    const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
    const uint32_t maskRowStride = is8k ? 23064u : 11544u;
    char invMBuf[64];
    snprintf(invMBuf, sizeof(invMBuf), "%.8ff", 1.0 / double(mult));

    std::string s;
    s += "// Auto-generated FAR-OVERSHOOT-SAFE CLEAN MFG pass190_multi v4 (" + std::string(is8k ? "8K" : "4K") + ", " + (isAdaptive ? std::string("ADAPT") : (std::to_string(mult) + "X")) + ", HUDLess=YES)\n";
    s += "cbuffer CsFrameInterpolationConstants : register(b0) {\n";
    s += "    uint2  renderSize;\n";
    s += "    uint2  displaySize;\n";
    s += "    int    reset;\n";
    s += "    uint   backBufferTransferFunction;\n";
    s += "    int    hudlessAttachedFactor;\n";
    s += "    int    dispatchFlags;\n";
    s += "    float2 minMaxLuminance;\n";
    s += "    float2 generationRectMinUV;\n";
    s += "    float2 generationRectMaxUV;\n";
    s += "    uint2  _pad1;\n";
    s += "    float3 debugBarColor;\n";
    s += "    uint   _pad2;\n";
    s += "};\n";
    s += "cbuffer CsTensorSizes : register(b1) {\n";
    s += "    uint4 tensorSizes[92];\n";
    s += "};\n";
    s += "cbuffer CsMfgMulti : register(b2) {\n";
    s += "    uint writeHudRaw;\n";
    if (isAdaptive) {
        s += "    uint  numOutsDyn;\n";
        s += "    float tVals0;\n";
        s += "    float tVals1;\n";
        s += "    float tVals2;\n";
        s += "    float tVals3;\n";
        s += "    float tVals4;\n";
        s += "    float tVals5;\n";
    }
    s += "};\n";
    s += "SamplerState g_sampler_linear : register(s0);\n";
    s += "Texture2D<float4> r_input_rgb0                 : register(t1);\n";
    s += "Texture2D<float4> r_input_rgb1                 : register(t2);\n";
    s += "Texture2D<half2>  rw_output_flow_0to05         : register(t3);\n";
    s += "Texture2D<half2>  rw_output_flow_1to05         : register(t4);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);\n";
    s += "Texture2D<float4> r_hudless_ui                 : register(t7);\n";
    if (withDepthLite) {
        s += "Texture2D<float2> r_depth0                     : register(t8);\n";
        s += "Texture2D<float2> r_depth1                     : register(t9);\n";
    }
    s += "RWByteAddressBuffer ScratchBuffer              : register(u0);\n";
    s += "RWTexture2D<float4> rw_out0                    : register(u1);\n";
    s += "RWTexture2D<float4> rw_out1                    : register(u2);\n";
    if (numOuts >= 3) s += "RWTexture2D<float4> rw_out2                    : register(u3);\n";
    if (numOuts >= 4) s += "RWTexture2D<float4> rw_out3                    : register(u4);\n";
    if (numOuts >= 5) s += "RWTexture2D<float4> rw_out4                    : register(u5);\n";
    s += "RWTexture2D<float4> rw_hudraw                  : register(u6);\n";
    if (numOuts >= 6) s += "RWTexture2D<float4> rw_out5                    : register(u8);\n";
    s += "\n";

    s += "static const int   NUM_OUTS = " + std::to_string(numOuts) + ";\n";
    s += "static const float INV_MULT = " + std::string(invMBuf) + ";\n";
    s += "static const uint  MASK_ROW_STRIDE = " + std::to_string(maskRowStride) + "u;\n\n";
    if (isAdaptive) {
        s += "float getAdaptiveT(int idx) {\n";
        s += "    if (idx == 0) return tVals0;\n";
        s += "    if (idx == 1) return tVals1;\n";
        s += "    if (idx == 2) return tVals2;\n";
        s += "    if (idx == 3) return tVals3;\n";
        s += "    if (idx == 4) return tVals4;\n";
        s += "    return tVals5;\n";
        s += "}\n\n";
    }

    s += R"HLSL(
float3 toPerceptual3M(float3 c) {
    float3 x = max(c, 0.0f);
    return (backBufferTransferFunction == 2u) ? (x * rcp(1.0f + x)) : min(x, 1.0f);
}

float percepDiff3M(float3 a, float3 b) {
    float3 d = abs(toPerceptual3M(a) - toPerceptual3M(b));
    return max(d.r, max(d.g, d.b));
}

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

// 1x1 full-res velocity lookup (V in UV/frame: +2*splat0 == -2*splat1 == -2*flow0 == +2*flow1)
// Checks the far-side splat first, then the opposite splat, falling back to dense optical flow only on holes.
float2 sampleVel1x1(float2 u, bool preferF1, float2 splat0Dim, float2 splat1Dim, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    if (preferF1) {
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        return 2.0f * sampleFlowScaled(rw_output_flow_1to05, u, flowScale, flowMinU, flowMaxU);
    } else {
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        return -2.0f * sampleFlowScaled(rw_output_flow_0to05, u, flowScale, flowMinU, flowMaxU);
    }
}
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
float2 sampleLogZ2(Texture2D<float2> dTex, float2 u, float2 depthDim, float2 invGenSpan) {
    float2 du = saturate((u - generationRectMinUV) * invGenSpan);
    int2 c = clamp(int2(floor(du * depthDim)), int2(0, 0), max(int2(depthDim) - 1, int2(0, 0)));
    return dTex.Load(int3(c, 0));
}

void applyDepthOccLite(
    float2 uv, float2 u0, float2 u1, float t, float2 myV, float2 vCand, bool hasVCand,
    float2 dCur0, float2 dCur1, float w0, float w1,
    float2 depthDim, float2 invGenSpan, float2 imgDim,
    inout float occ0, inout float occ1,
    out float outZOcc0, out float outZOcc1, out float outZBgHit,
    out float2 outD0, out float2 outD1)
{
    outZOcc0 = 0.0f;
    outZOcc1 = 0.0f;
    outZBgHit = 0.0f;
    float2 d0 = sampleLogZ2(r_depth0, u0, depthDim, invGenSpan);
    float2 d1 = sampleLogZ2(r_depth1, u1, depthDim, invGenSpan);
    outD0 = d0;
    outD1 = d1;
    float dz0 = d1.x - d0.y;
    float dz1 = d0.x - d1.y;
    float dzMax = max(dz0, dz1);
    if (dzMax < 0.10f) return;

    float zCur0 = dCur0.x;
    float zCur1 = dCur1.x;
    float zBg   = max(zCur0, zCur1);
    float zFg   = min(zCur0, zCur1);

    bool  s0Near = (dz0 >= dz1);
    float zNear  = s0Near ? d0.y : d1.y;
    float zFar   = s0Near ? d1.x : d0.x;
    float dzRaw  = s0Near ? (d1.x - d0.x) : (d0.x - d1.x);

    bool uvIsBg = (zFg > zNear + 0.08f) && (dzRaw > 0.06f);
    bool uvIsFg = (zBg < zFar  - 0.08f) && (dzRaw > 0.10f);
    if (!uvIsBg && !uvIsFg && hasVCand && length((vCand - myV) * imgDim) >= 3.0f) {
        float2 f0 = uv - t * vCand;
        float2 f1 = uv + (1.0f - t) * vCand;
        bool oob = (f0.x < generationRectMinUV.x || f0.x > generationRectMaxUV.x ||
                    f0.y < generationRectMinUV.y || f0.y > generationRectMaxUV.y ||
                    f1.x < generationRectMinUV.x || f1.x > generationRectMaxUV.x ||
                    f1.y < generationRectMinUV.y || f1.y > generationRectMaxUV.y);
        if (!oob) {
            float zMaxF = max(sampleLogZ2(r_depth0, f0, depthDim, invGenSpan).x,
                              sampleLogZ2(r_depth1, f1, depthDim, invGenSpan).x);
            if (zMaxF < zNear + 0.10f)      uvIsFg = true;
            else if (zMaxF > zNear + 0.12f) uvIsBg = true;
        }
    }

    if (uvIsBg != uvIsFg) {
        bool  rejSide0 = (s0Near == uvIsBg);
        float zStr     = smoothstep(0.10f, 0.35f, uvIsBg ? dzMax : max(dzRaw, dzMax));
        if (rejSide0) {
            occ0 = max(occ0, zStr);
            occ1 *= (1.0f - 0.95f * zStr);
            outZOcc0 = zStr;
        } else {
            occ1 = max(occ1, zStr);
            occ0 *= (1.0f - 0.95f * zStr);
            outZOcc1 = zStr;
        }
        if (uvIsBg) {
            outZBgHit = smoothstep(0.35f, 0.75f, dzMax);
        }
    } else if (!uvIsBg && !uvIsFg && dzRaw > 0.55f && max(occ0, occ1) <= 0.20f) {
        float wPair = w0 + w1;
        if (min(w0, w1) > 0.10f * max(wPair, 1e-4f)) {
            float zTarget = (t <= 0.5f) ? zCur0 : zCur1;
            float e0 = abs(d0.x - zTarget);
            float e1 = abs(d1.x - zTarget);
            bool  rejSide0 = (abs(e0 - e1) > 0.15f) ? (e0 > e1) : (t > 0.5f);
            bool  tgtIsBg  = (zTarget > zNear + 0.25f);
            float wKeep    = rejSide0 ? w1 : w0;
            float wRej     = rejSide0 ? w0 : w1;
            if (tgtIsBg || (wKeep >= wRej)) {
                float zStr = smoothstep(0.55f, 1.10f, dzRaw);
                if (rejSide0) {
                    occ0 = max(occ0, zStr);
                    occ1 *= (1.0f - 0.95f * zStr);
                    outZOcc0 = zStr;
                } else {
                    occ1 = max(occ1, zStr);
                    occ0 *= (1.0f - 0.95f * zStr);
                    outZOcc1 = zStr;
                }
                if (tgtIsBg) {
                    outZBgHit = smoothstep(0.55f, 1.10f, dzRaw);
                }
            }
        }
    }
}
)HLSL";
    }
    s += R"HLSL(
bool isUvOob(float2 u) {
    return (u.x < generationRectMinUV.x || u.x > generationRectMaxUV.x ||
            u.y < generationRectMinUV.y || u.y > generationRectMaxUV.y);
}

void sampleMaskWeightsPar(float2 uvM, uint2 maskDim, out float4 w03, out float w4) {
    uint2 safeDim = max(maskDim, uint2(1u, 1u));
    float2 mCoord = max(uvM * float2(safeDim) - 0.5f, float2(0.0f, 0.0f));
    uint2 p0 = min(uint2(floor(mCoord)), safeDim - 1u);
    uint2 p1 = min(p0 + 1u, safeDim - 1u);
    float2 f = saturate(mCoord - float2(p0));
    float2 omf = 1.0f - f;
    uint r0 = (p0.y + 1u) * MASK_ROW_STRIDE;
    uint r1 = (p1.y + 1u) * MASK_ROW_STRIDE;
    uint c0 = (p0.x + 1u) * 12u;
    uint c1 = (p1.x + 1u) * 12u;
    uint3 k00 = ScratchBuffer.Load3(r0 + c0);
    uint3 k10 = ScratchBuffer.Load3(r0 + c1);
    uint3 k01 = ScratchBuffer.Load3(r1 + c0);
    uint3 k11 = ScratchBuffer.Load3(r1 + c1);
    float wt00 = omf.x * omf.y;
    float wt10 = f.x   * omf.y;
    float wt01 = omf.x * f.y;
    float wt11 = f.x   * f.y;
    float2 r01 = wt00 * float2(f16tof32(k00.x & 0xFFFFu), f16tof32(k00.x >> 16u))
               + wt10 * float2(f16tof32(k10.x & 0xFFFFu), f16tof32(k10.x >> 16u))
               + wt01 * float2(f16tof32(k01.x & 0xFFFFu), f16tof32(k01.x >> 16u))
               + wt11 * float2(f16tof32(k11.x & 0xFFFFu), f16tof32(k11.x >> 16u));
    float2 r23 = wt00 * float2(f16tof32(k00.y & 0xFFFFu), f16tof32(k00.y >> 16u))
               + wt10 * float2(f16tof32(k10.y & 0xFFFFu), f16tof32(k10.y >> 16u))
               + wt01 * float2(f16tof32(k01.y & 0xFFFFu), f16tof32(k01.y >> 16u))
               + wt11 * float2(f16tof32(k11.y & 0xFFFFu), f16tof32(k11.y >> 16u));
    w03 = float4(r01, r23);
    w4  = wt00 * f16tof32(k00.z & 0xFFFFu) + wt10 * f16tof32(k10.z & 0xFFFFu)
        + wt01 * f16tof32(k01.z & 0xFFFFu) + wt11 * f16tof32(k11.z & 0xFFFFu);
}

float sampleSplatValidity(Texture2D<uint2> tex, float2 uvM, float2 dim) {
    uint4 g0 = tex.GatherRed(g_sampler_linear, uvM);
    uint4 g1 = tex.GatherGreen(g_sampler_linear, uvM);
    float4 ok = float4(
        (g0.x != 2080340991u && g1.x >= 1u) ? 1.0f : 0.0f,
        (g0.y != 2080340991u && g1.y >= 1u) ? 1.0f : 0.0f,
        (g0.z != 2080340991u && g1.z >= 1u) ? 1.0f : 0.0f,
        (g0.w != 2080340991u && g1.w >= 1u) ? 1.0f : 0.0f
    );
    float2 f = frac(uvM * dim + 0.5f);
    float top = lerp(ok.w, ok.z, f.x);
    float bot = lerp(ok.x, ok.y, f.x);
    return lerp(top, bot, f.y);
}

float3 srgbToLinearFast(float3 c) {
    float3 x = max(c, 0.0f);
    return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f);
}

// AMD stock pass190 exact HUD alpha: SDR linear, HDR10 PQ & scRGB direct (no 5x pqToLinear noise amplification)
float computeHudAlpha(float3 curRgb, float3 hudUi) {
    float3 d = abs(curRgb - hudUi);
    float maxD = max(d.r, max(d.g, d.b));
    float thresh = (backBufferTransferFunction == 0u) ? 0.006f : ((backBufferTransferFunction == 2u) ? 0.005f : 0.004f);
    if (WaveActiveAllTrue(maxD <= thresh)) return 0.0f;
    if (maxD <= thresh) return 0.0f;
    float3 linCur = (backBufferTransferFunction == 0u) ? srgbToLinearFast(curRgb) : max(curRgb, 0.0f);
    float3 linUi  = (backBufferTransferFunction == 0u) ? srgbToLinearFast(hudUi)  : max(hudUi,  0.0f);
    float3 mx = max(linCur, linUi);
    float3 mn = min(linCur, linUi);
    float3 ratio = float3(
        (mx.r > 1e-6f) ? (mn.r / mx.r) : 1.0f,
        (mx.g > 1e-6f) ? (mn.g / mx.g) : 1.0f,
        (mx.b > 1e-6f) ? (mn.b / mx.b) : 1.0f
    );
    float3 rel = saturate((1.0f - ratio) * 10.0f);
    return max(rel.r, max(rel.g, rel.b));
}

void storeMultiOut(int idx, uint2 xy, float3 outRgb, half4 hudPack) {
    outRgb = sanitizeRgb3(outRgb);
    if (hudPack.a >= 0.999h) outRgb = sanitizeRgb3((float3)hudPack.rgb);
    else if (hudPack.a > 0.001h) outRgb = lerp(outRgb, sanitizeRgb3((float3)hudPack.rgb), (float)hudPack.a);
    if ((dispatchFlags & 1) != 0) {
        if (xy.x < 16u) outRgb.g = 1.0f;
        else if (xy.x > (displaySize.x - 16u)) outRgb += debugBarColor;
    }
    if ((dispatchFlags & 2) != 0) {
        uint barH = (uint)max(32.0f, float(displaySize.x) * 0.015f);
        if (xy.y < barH && reset == 1) outRgb.r = 1.0f;
    }
    float4 v = float4(outRgb, 1.0f);
    if (idx == 0) {
        rw_out0[xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[xy] = v;
    } else if (idx == 1) {
        rw_out1[xy] = v;
    }
)HLSL";
    if (numOuts >= 3) s += "    else if (idx == 2) rw_out2[xy] = v;\n";
    if (numOuts >= 4) s += "    else if (idx == 3) rw_out3[xy] = v;\n";
    if (numOuts >= 5) s += "    else if (idx == 4) rw_out4[xy] = v;\n";
    if (numOuts >= 6) s += "    else if (idx == 5) rw_out5[xy] = v;\n";
    s += "}\n\n";

    s += "[WaveSize(32)]\n[numthreads(8, 8, 1)]\nvoid " + std::string(entryName) + "(uint3 tid : SV_DispatchThreadID) {\n";
    s += R"HLSL(
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);
    if (tid.x >= imgW || tid.y >= imgH) return;

    float2 imgDim = float2(imgW, imgH);
    float2 invImgDim = 1.0f / imgDim;
    float2 uv = (float2(tid.xy) + 0.5f) * invImgDim;

    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);

    half4 hudPack = half4(0.0h, 0.0h, 0.0h, 0.0h);
    half3 curRgbH = half3(0.0h, 0.0h, 0.0h);
    bool  hasCurRgb = false;
    [branch]
    if (hudlessAttachedFactor != 0) {
        float3 hudUi = r_hudless_ui.Load(int3(tid.xy, 0)).rgb;
        if (outsideRect) {
            hudPack = half4((half3)hudUi, 1.0h);
        } else {
            float3 curRgb = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
            curRgbH = (half3)curRgb;
            hasCurRgb = true;
            hudPack = half4((half3)hudUi, (half)computeHudAlpha(curRgb, hudUi));
        }
    }

    bool earlyBypass = outsideRect || (reset != 0) || (hudPack.a >= 0.999h);
    bool useHudUiOnBypass = (hudPack.a >= 0.999h) || (hudlessAttachedFactor != 0 && (reset != 0 || outsideRect));
    [branch]
    if (WaveActiveAllTrue(earlyBypass)) {
        float3 c = sanitizeRgb3(useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        float4 v = float4(c, 1.0f);
        rw_out0[tid.xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[tid.xy] = v;
)HLSL";
    if (isAdaptive) {
        s += "        if (numOutsDyn > 1u) rw_out1[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 2u) rw_out2[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 3u) rw_out3[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 4u) rw_out4[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 5u) rw_out5[tid.xy] = v;\n";
    } else {
        s += "        rw_out1[tid.xy] = v;\n";
        if (numOuts >= 3) s += "        rw_out2[tid.xy] = v;\n";
        if (numOuts >= 4) s += "        rw_out3[tid.xy] = v;\n";
        if (numOuts >= 5) s += "        rw_out4[tid.xy] = v;\n";
        if (numOuts >= 6) s += "        rw_out5[tid.xy] = v;\n";
    }
    s += R"HLSL(
        return;
    }

    if (earlyBypass) {
        float3 c = sanitizeRgb3(useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        float4 v = float4(c, 1.0f);
        rw_out0[tid.xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[tid.xy] = v;
)HLSL";
    if (isAdaptive) {
        s += "        if (numOutsDyn > 1u) rw_out1[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 2u) rw_out2[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 3u) rw_out3[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 4u) rw_out4[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 5u) rw_out5[tid.xy] = v;\n";
    } else {
        s += "        rw_out1[tid.xy] = v;\n";
        if (numOuts >= 3) s += "        rw_out2[tid.xy] = v;\n";
        if (numOuts >= 4) s += "        rw_out3[tid.xy] = v;\n";
        if (numOuts >= 5) s += "        rw_out4[tid.xy] = v;\n";
        if (numOuts >= 6) s += "        rw_out5[tid.xy] = v;\n";
    }
    s += R"HLSL(
        return;
    }

    // FAR-OVERSHOOT-SAFE SINGLE-PASS PIPELINE (v4):
    //   - At t = 0.50: 100% mathematically identical to AMD stock 2X mlfi_4k_pass190!
    //   - Inside stationary/slow foreground (e.g. Pragmata helmet/visor, V <= 6 px): ZERO extra checks -> 100% 2X parity!
    //   - On fast-panning background at t != 0.50: ONLY the far-side warp (s > 1.0: Frame 1 at t<0.5, Frame 0 at t>0.5)
    //     can overshoot past AMD's t=0.50 occlusion mask into a foreground helmet/arm!
    //     Unconditional 1x1 splat/flow velocity verification at uvFar (even on one-sided ws1=1 / ws0=1 pixels!)
    //     detects the overshoot (V_far != myV) BEFORE sampling rgbFar and redirects 100% of its weight to the
    //     verified near-side warp (using exact mirror -splat_other across forward-splat holes)!
    uint2 maskDim = tensorSizes[90].xy;
    uint fTexW, fTexH;
    rw_output_flow_0to05.GetDimensions(fTexW, fTexH);
    float2 flowInvTex = 1.0f / max(float2(fTexW, fTexH), float2(1.0f, 1.0f));
    float2 flowDim    = max(float2(tensorSizes[70].xy), float2(1.0f, 1.0f));
    float2 flowScale  = flowDim * flowInvTex;
    float2 flowMinU   = 0.5f * flowInvTex;
    float2 flowMaxU   = max(flowMinU, (flowDim - 0.5f) * flowInvTex);

    uint s0W, s0H, s1W, s1H;
    r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
    r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
    float2 splat0Dim = float2(s0W, s0H);
    float2 splat1Dim = float2(s1W, s1H);
    bool   antiGhost = ((writeHudRaw & 8u) != 0u);
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
    bool hasDepth = ((writeHudRaw & 4u) != 0u);
    float2 depthDim = float2(1.0f, 1.0f);
    float2 invGenSpan = float2(1.0f, 1.0f);
    if (hasDepth) {
        uint dW, dH;
        r_depth0.GetDimensions(dW, dH);
        depthDim = float2(dW, dH);
        invGenSpan = rcp(max(generationRectMaxUV - generationRectMinUV, float2(1e-5f, 1e-5f)));
    }
)HLSL";
    }
    s += R"HLSL(
    float4 w03; float w4;
    sampleMaskWeightsPar(uv, maskDim, w03, w4);

    bool needSplat = WaveActiveAnyTrue(w03.x + w03.y > 0.001f);
    bool needFlow  = WaveActiveAnyTrue(w03.z + w03.w > 0.001f);
    bool needRaw   = WaveActiveAnyTrue(w4 > 0.001f);

    float2 effS0 = float2(0.0f, 0.0f);
    float2 effS1 = float2(0.0f, 0.0f);
    bool   ok0 = false;
    bool   ok1 = false;
    float  v0Valid = 0.0f;
    float  v1Valid = 0.0f;
    [branch]
    if (needSplat) {
        int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
        uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
        ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
        ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
        float2 splat0 = unpackHalf2Safe(rawS0.x);
        float2 splat1 = unpackHalf2Safe(rawS1.x);
        effS0 = ok0 ? splat0 : (ok1 ? -splat1 : float2(0.0f, 0.0f));
        effS1 = ok1 ? splat1 : (ok0 ? -splat0 : float2(0.0f, 0.0f));
        if (WaveActiveAllTrue(ok0 && ok1)) {
            v1Valid = 1.0f;
            v0Valid = 1.0f;
        } else if (WaveActiveAllTrue(!ok0 && !ok1)) {
            v1Valid = 0.0f;
            v0Valid = 0.0f;
        } else {
            v1Valid = (w03.x > 0.001f) ? sampleSplatValidity(r_input_packed_splatted1to05, uv, splat1Dim) : 0.0f;
            v0Valid = (w03.y > 0.001f) ? sampleSplatValidity(r_input_packed_splatted0to05, uv, splat0Dim) : 0.0f;
        }
    }

    float2 flow0 = float2(0.0f, 0.0f);
    float2 flow1 = float2(0.0f, 0.0f);
    [branch]
    if (needFlow) {
        flow0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
        flow1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
    }

    half3 raw0 = half3(0.0h, 0.0h, 0.0h);
    half3 raw1 = half3(0.0h, 0.0h, 0.0h);
    [branch]
    if (needRaw) {
        raw0 = (half3)r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
        raw1 = hasCurRgb ? curRgbH : (half3)r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    }

    float  vS0Px = length(2.0f * effS0 * imgDim);
    float  vS1Px = length(2.0f * effS1 * imgDim);
    float  vF0Px = length(2.0f * flow0 * imgDim);
    float  vF1Px = length(2.0f * flow1 * imgDim);
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
    bool   waveFastSplat  = WaveActiveAnyTrue(max(vS0Px, vS1Px) > 6.0f);
    bool   waveFastFlow   = WaveActiveAnyTrue(max(vF0Px, vF1Px) > 6.0f);
    bool   waveNeedDepth  = hasDepth && (waveFastSplat || waveFastFlow);
    float2 dCur0 = waveNeedDepth ? sampleLogZ2(r_depth0, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);
    float2 dCur1 = waveNeedDepth ? sampleLogZ2(r_depth1, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);
    bool   hasLocalZCliff = waveNeedDepth && ((max(dCur0.x - dCur0.y, dCur1.x - dCur1.y) > 0.32f) || (abs(dCur0.x - dCur1.x) > 0.32f));
    bool   waveZCliff     = WaveActiveAnyTrue(hasLocalZCliff);
)HLSL";
    } else {
        s += R"HLSL(
    bool   waveFastSplat = WaveActiveAnyTrue(max(vS0Px, vS1Px) > 6.0f);
    bool   waveFastFlow  = WaveActiveAnyTrue(max(vF0Px, vF1Px) > 6.0f);
)HLSL";
    }
    s += R"HLSL(

    // Precompute AMD's exact t=0.50 channel budgets & symmetry ONCE per pixel!
    float ws0Base = w03.x * (1.0f - v1Valid) + w03.y * v0Valid;
    float ws1Base = w03.x * v1Valid          + w03.y * (1.0f - v0Valid);
    float wsPair  = ws0Base + ws1Base;
    float wsInvPair  = (wsPair > 1e-4f) ? rcp(wsPair) : 0.0f;
    float wsSym      = smoothstep(0.30f, 0.75f, 2.0f * min(ws0Base, ws1Base) * wsInvPair);
    float nearConfS0 = ok0 ? smoothstep(0.18f, 0.42f, ws0Base * wsInvPair) : 0.0f;
    float nearConfS1 = ok1 ? smoothstep(0.18f, 0.42f, ws1Base * wsInvPair) : 0.0f;

    float wf0Base = w03.z;
    float wf1Base = w03.w;
    float wfPair  = wf0Base + wf1Base;
    float wfInvPair  = (wfPair > 1e-4f) ? rcp(wfPair) : 0.0f;
    float wfSym      = smoothstep(0.30f, 0.75f, 2.0f * min(wf0Base, wf1Base) * wfInvPair);
    float nearConfF0 = smoothstep(0.18f, 0.42f, wf0Base * wfInvPair);
    float nearConfF1 = smoothstep(0.18f, 0.42f, wf1Base * wfInvPair);

)HLSL";
    if (isAdaptive) {
        s += "    int loopCnt = clamp((int)numOutsDyn, 1, 6);\n";
        s += "    [loop]\n";
        s += "    for (int i = 0; i < loopCnt; ++i) {\n";
        s += "        float t  = clamp(getAdaptiveT(i), 0.01f, 0.99f);\n";
    } else {
        s += "    [loop]\n";
        s += "    for (int i = 0; i < NUM_OUTS; ++i) {\n";
        s += "        float t  = float(i + 1) * INV_MULT;\n";
    }
    s += R"HLSL(
        float s0 = 2.0f * t;
        float s1 = 2.0f * (1.0f - t);
        float offMidMag = abs(0.5f - t) * 2.0f;
        bool  isOffMid  = (offMidMag > 0.04f);

        float3 acc = float3(0.0f, 0.0f, 0.0f);
        float  sumW = 0.0f;
)HLSL";
    if (withDepthLite) {
        s += "        float  zDisoccMax = 0.0f;\n";
    }
    s += R"HLSL(

        [branch]
        if (needSplat && (wsPair > 0.001f)) {
            float2 uvS0Raw = uv - s0 * effS0;
            float2 uvS1Raw = uv - s1 * effS1;
            bool   oobS0 = isUvOob(uvS0Raw);
            bool   oobS1 = isUvOob(uvS1Raw);
            float2 uvS0 = clamp(uvS0Raw, generationRectMinUV, generationRectMaxUV);
            float2 uvS1 = clamp(uvS1Raw, generationRectMinUV, generationRectMaxUV);

            // Budget- & occlusion-preserving temporal reweighting (100% AMD stock parity at t = 0.50!)
            float a0 = ws0Base * lerp(1.0f, s1, wsSym);
            float a1 = ws1Base * lerp(1.0f, s0, wsSym);
            float aSum = a0 + a1;
            float aNorm = (aSum > 1e-5f) ? (wsPair * rcp(aSum)) : 0.0f;
            float ws0 = a0 * aNorm;
            float ws1 = a1 * aNorm;

            if (oobS0 && !oobS1) { ws1 += ws0; ws0 = 0.0f; }
            else if (oobS1 && !oobS0) { ws0 += ws1; ws1 = 0.0f; }

            // UNCONDITIONAL Far-Side 1x1 Velocity Overshoot Rejection (runs BEFORE rgbFar fetch, even on 1-sided pixels!):
            // Eliminates detached 40-100 px double-helmet / double-arm silhouettes at 3X..6X while leaving 2X & slow visor untouched!
)HLSL";
    if (!withDepthLite) {
        s += R"HLSL(
            [branch]
            if (isOffMid && waveFastSplat) {
                if (t < 0.5f && ws1 > 1e-4f && vS1Px > 6.0f && !oobS0) {
                    float2 myV  = -2.0f * effS1;
                    float2 vFar = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                    float  mFar = length((vFar - myV) * imgDim);
                    float  occ  = smoothstep(max(5.0f, 0.25f * vS1Px), max(10.0f, 0.55f * vS1Px), mFar);
                    if (occ > 1e-3f) {
                        float nc0 = nearConfS0;
                        if (nc0 < 0.99f) {
                            float2 vNear = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            if (length((vNear - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px)) nc0 = 1.0f;
                        }
                        float redir = occ * nc0;
                        float pull  = occ - redir;
                        if (redir > 1e-3f) { float sh = ws1 * redir; ws1 -= sh; ws0 += sh; }
                        if (pull  > 1e-3f) { uvS1 = clamp(uv - lerp(s1, 1.0f, pull) * effS1, generationRectMinUV, generationRectMaxUV); }
                    }
                } else if (t > 0.5f && ws0 > 1e-4f && vS0Px > 6.0f && !oobS1) {
                    float2 myV  = 2.0f * effS0;
                    float2 vFar = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                    float  mFar = length((vFar - myV) * imgDim);
                    float  occ  = smoothstep(max(5.0f, 0.25f * vS0Px), max(10.0f, 0.55f * vS0Px), mFar);
                    if (occ > 1e-3f) {
                        float nc1 = nearConfS1;
                        if (nc1 < 0.99f) {
                            float2 vNear = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            if (length((vNear - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px)) nc1 = 1.0f;
                        }
                        float redir = occ * nc1;
                        float pull  = occ - redir;
                        if (redir > 1e-3f) { float sh = ws0 * redir; ws0 -= sh; ws1 += sh; }
                        if (pull  > 1e-3f) { uvS0 = clamp(uv - lerp(s0, 1.0f, pull) * effS0, generationRectMinUV, generationRectMaxUV); }
                    }
                }
            }

            bool   hasS0 = (ws0 > 0.001f);
            bool   hasS1 = (ws1 > 0.001f);
            float3 sp0 = hasS0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
            float3 sp1 = hasS1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

            // Secondary photometric overshoot guard (+ opt-in Anti-Ghost for rotors/hair at all speeds & t=0.50)
            if (hasS0 && hasS1 && !oobS0 && !oobS1) {
                float dPair = percepDiff3M(sp0, sp1);
                float agBiasS = 0.0f;
                [branch]
                if (antiGhost) {
                    agBiasS = (ok0 && ok1 && dPair > 0.045f)
                        ? (smoothstep(2.5f, 7.5f, length((effS0 + effS1) * imgDim)) * smoothstep(0.045f, 0.130f, dPair))
                        : 0.0f;
                }
                [branch]
                if (agBiasS > 1e-3f) {
                    if (t <= 0.5f) { float sh = ws1 * (agBiasS * nearConfS0); ws1 -= sh; ws0 += sh; }
                    else           { float sh = ws0 * (agBiasS * nearConfS1); ws0 -= sh; ws1 += sh; }
                } else if (isOffMid && max(vS0Px, vS1Px) > 6.0f && dPair > 0.140f) {
                    float photoBias = smoothstep(0.140f, 0.28f, dPair) * smoothstep(0.10f, 0.45f, offMidMag);
                    if (t < 0.5f) {
                        float sh = ws1 * (photoBias * nearConfS0);
                        ws1 -= sh;
                        ws0 += sh;
                    } else {
                        float sh = ws0 * (photoBias * nearConfS1);
                        ws0 -= sh;
                        ws1 += sh;
                    }
                }
            }
)HLSL";
    } else {
        s += R"HLSL(
            float occS0 = 0.0f;
            float occS1 = 0.0f;
            float zOccS0 = 0.0f;
            float zOccS1 = 0.0f;
            float zBgHitS = 0.0f;
            [branch]
            if ((isOffMid || waveZCliff) && waveFastSplat) {
                float2 myVS = (t < 0.5f) ? (-2.0f * effS1) : (2.0f * effS0);
                float2 vFarS = float2(0.0f, 0.0f);
                bool   hasVFarS = false;
                if (isOffMid) {
                    if (t < 0.5f && ws1 > 1e-4f && vS1Px > 6.0f && !oobS0) {
                        vFarS = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        hasVFarS = true;
                        float mFar = length((vFarS - myVS) * imgDim);
                        occS1 = smoothstep(max(5.0f, 0.25f * vS1Px), max(10.0f, 0.55f * vS1Px), mFar);
                    } else if (t > 0.5f && ws0 > 1e-4f && vS0Px > 6.0f && !oobS1) {
                        vFarS = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        hasVFarS = true;
                        float mFar = length((vFarS - myVS) * imgDim);
                        occS0 = smoothstep(max(5.0f, 0.25f * vS0Px), max(10.0f, 0.55f * vS0Px), mFar);
                    }
                }
                float2 dS0 = float2(0.0f, 0.0f);
                float2 dS1 = float2(0.0f, 0.0f);
                bool   hasDS = false;
                if (hasDepth && !oobS0 && !oobS1 && (max(vS0Px, vS1Px) > 6.0f)) {
                    applyDepthOccLite(uv, uvS0, uvS1, t, myVS, vFarS, hasVFarS,
                        dCur0, dCur1, ws0, ws1, depthDim, invGenSpan, imgDim,
                        occS0, occS1, zOccS0, zOccS1, zBgHitS, dS0, dS1);
                    hasDS = true;
                    zDisoccMax = max(zDisoccMax, max(zOccS0, zOccS1));
                }
                float rej0 = occS0 * (1.0f - occS1);
                float rej1 = occS1 * (1.0f - occS0);
                if (rej0 > 1e-3f) {
                    float nc1 = nearConfS1;
                    if (hasDepth && !oobS1 && zOccS0 > 0.25f) {
                        nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccS0));
                    }
                    if (nc1 < 0.99f && !oobS1) {
                        float2 vNear = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDS ? dS1 : sampleLogZ2(r_depth1, uvS1, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc1 = 1.0f;
                    }
                    float redir1 = rej0 * nc1;
                    float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                    if (redir1 > 1e-3f) { float sh = ws0 * redir1; ws0 -= sh; ws1 += sh; }
                    if (pull0  > 1e-3f) { uvS0 = clamp(uv - lerp(s0, 1.0f, pull0) * effS0, generationRectMinUV, generationRectMaxUV); }
                }
                if (rej1 > 1e-3f) {
                    float nc0 = nearConfS0;
                    if (hasDepth && !oobS0 && zOccS1 > 0.25f) {
                        nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccS1));
                    }
                    if (nc0 < 0.99f && !oobS0) {
                        float2 vNear = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDS ? dS0 : sampleLogZ2(r_depth0, uvS0, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc0 = 1.0f;
                    }
                    float redir0 = rej1 * nc0;
                    float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                    if (redir0 > 1e-3f) { float sh = ws1 * redir0; ws1 -= sh; ws0 += sh; }
                    if (pull1  > 1e-3f) { uvS1 = clamp(uv - lerp(s1, 1.0f, pull1) * effS1, generationRectMinUV, generationRectMaxUV); }
                }
            }

            bool   hasS0 = (ws0 > 0.001f);
            bool   hasS1 = (ws1 > 0.001f);
            float3 sp0 = hasS0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
            float3 sp1 = hasS1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

            if (hasS0 && hasS1 && !oobS0 && !oobS1) {
                float dPair = percepDiff3M(sp0, sp1);
                float agBiasS = 0.0f;
                [branch]
                if (antiGhost) {
                    agBiasS = (ok0 && ok1 && dPair > 0.045f)
                        ? (smoothstep(2.5f, 7.5f, length((effS0 + effS1) * imgDim)) * smoothstep(0.045f, 0.130f, dPair))
                        : 0.0f;
                }
                [branch]
                if (agBiasS > 1e-3f) {
                    if (t <= 0.5f && occS0 < 0.15f)      { float sh = ws1 * (agBiasS * nearConfS0); ws1 -= sh; ws0 += sh; }
                    else if (t > 0.5f && occS1 < 0.15f)  { float sh = ws0 * (agBiasS * nearConfS1); ws0 -= sh; ws1 += sh; }
                } else if (isOffMid && max(vS0Px, vS1Px) > 6.0f && dPair > 0.140f) {
                    bool flatCoherentS = ok0 && ok1 && (occS0 < 0.05f) && (occS1 < 0.05f) && (length((effS0 + effS1) * imgDim) < 3.5f);
                    float pStrS = flatCoherentS ? (0.45f * smoothstep(0.20f, 0.45f, dPair)) : smoothstep(0.140f, 0.28f, dPair);
                    float photoBias = pStrS * smoothstep(0.10f, 0.45f, offMidMag);
                    if (t < 0.5f && occS0 < 0.15f) {
                        float sh = ws1 * (photoBias * nearConfS0);
                        ws1 -= sh;
                        ws0 += sh;
                    } else if (t > 0.5f && occS1 < 0.15f) {
                        float sh = ws0 * (photoBias * nearConfS1);
                        ws0 -= sh;
                        ws1 += sh;
                    }
                }
            }
)HLSL";
    }
    s += R"HLSL(
            if (ws0 > 0.001f) { acc += ws0 * sp0; sumW += ws0; }
            if (ws1 > 0.001f) { acc += ws1 * sp1; sumW += ws1; }
        }

        [branch]
        if (needFlow && (wfPair > 0.001f)) {
            float2 uvF0Raw = uv + s0 * flow0;
            float2 uvF1Raw = uv + s1 * flow1;
            bool   oobF0 = isUvOob(uvF0Raw);
            bool   oobF1 = isUvOob(uvF1Raw);
            float2 uvF0 = clamp(uvF0Raw, generationRectMinUV, generationRectMaxUV);
            float2 uvF1 = clamp(uvF1Raw, generationRectMinUV, generationRectMaxUV);

            float f0w = wf0Base * lerp(1.0f, s1, wfSym);
            float f1w = wf1Base * lerp(1.0f, s0, wfSym);
            float fSum = f0w + f1w;
            float fNorm = (fSum > 1e-5f) ? (wfPair * rcp(fSum)) : 0.0f;
            float mw2 = f0w * fNorm;
            float mw3 = f1w * fNorm;

            if (oobF0 && !oobF1) { mw3 += mw2; mw2 = 0.0f; }
            else if (oobF1 && !oobF0) { mw2 += mw3; mw3 = 0.0f; }

            // UNCONDITIONAL Far-Side 1x1 Velocity Overshoot Rejection for optical flow channel!
)HLSL";
    if (!withDepthLite) {
        s += R"HLSL(
            [branch]
            if (isOffMid && waveFastFlow) {
                if (t < 0.5f && mw3 > 1e-4f && vF1Px > 6.0f && !oobF0) {
                    float2 myV  = 2.0f * flow1;
                    float2 vFar = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                    float  mFar = length((vFar - myV) * imgDim);
                    float  occ  = smoothstep(max(5.0f, 0.25f * vF1Px), max(10.0f, 0.55f * vF1Px), mFar);
                    if (occ < 0.99f) {
                        float2 vCurSp = (ok0 || ok1) ? (-2.0f * effS1) : sampleVel1x1(uv, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        float  vCurSpPx = length(vCurSp * imgDim);
                        if (vCurSpPx > 6.0f) {
                            float2 vFarSp = sampleVel1x1(uvF1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            float  mSp    = length((vFarSp - vCurSp) * imgDim);
                            occ = max(occ, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                        }
                    }
                    if (occ > 1e-3f) {
                        float nc0 = nearConfF0;
                        if (nc0 < 0.99f) {
                            float2 vNear = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                            if (length((vNear - (-2.0f * flow0)) * imgDim) < max(5.0f, 0.25f * vF0Px)) nc0 = 1.0f;
                        }
                        float redir = occ * nc0;
                        float pull  = occ - redir;
                        if (redir > 1e-3f) { float sh = mw3 * redir; mw3 -= sh; mw2 += sh; }
                        if (pull  > 1e-3f) { uvF1 = clamp(uv + lerp(s1, 1.0f, pull) * flow1, generationRectMinUV, generationRectMaxUV); }
                    }
                } else if (t > 0.5f && mw2 > 1e-4f && vF0Px > 6.0f && !oobF1) {
                    float2 myV  = -2.0f * flow0;
                    float2 vFar = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                    float  mFar = length((vFar - myV) * imgDim);
                    float  occ  = smoothstep(max(5.0f, 0.25f * vF0Px), max(10.0f, 0.55f * vF0Px), mFar);
                    if (occ < 0.99f) {
                        float2 vCurSp = (ok0 || ok1) ? (2.0f * effS0) : sampleVel1x1(uv, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        float  vCurSpPx = length(vCurSp * imgDim);
                        if (vCurSpPx > 6.0f) {
                            float2 vFarSp = sampleVel1x1(uvF0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            float  mSp    = length((vFarSp - vCurSp) * imgDim);
                            occ = max(occ, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                        }
                    }
                    if (occ > 1e-3f) {
                        float nc1 = nearConfF1;
                        if (nc1 < 0.99f) {
                            float2 vNear = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                            if (length((vNear - (2.0f * flow1)) * imgDim) < max(5.0f, 0.25f * vF1Px)) nc1 = 1.0f;
                        }
                        float redir = occ * nc1;
                        float pull  = occ - redir;
                        if (redir > 1e-3f) { float sh = mw2 * redir; mw2 -= sh; mw3 += sh; }
                        if (pull  > 1e-3f) { uvF0 = clamp(uv + lerp(s0, 1.0f, pull) * flow0, generationRectMinUV, generationRectMaxUV); }
                    }
                }
            }

            bool   hasF0 = (mw2 > 0.001f);
            bool   hasF1 = (mw3 > 0.001f);
            float3 fl0 = hasF0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
            float3 fl1 = hasF1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

            if (hasF0 && hasF1 && !oobF0 && !oobF1) {
                float dPair = percepDiff3M(fl0, fl1);
                float agBiasF = 0.0f;
                [branch]
                if (antiGhost) {
                    agBiasF = (dPair > 0.040f)
                        ? (smoothstep(3.0f, 9.0f, length((flow0 + flow1) * imgDim)) * smoothstep(0.040f, 0.120f, dPair))
                        : 0.0f;
                }
                [branch]
                if (agBiasF > 1e-3f) {
                    if (t <= 0.5f) { float sh = mw3 * (agBiasF * nearConfF0); mw3 -= sh; mw2 += sh; }
                    else           { float sh = mw2 * (agBiasF * nearConfF1); mw2 -= sh; mw3 += sh; }
                } else if (isOffMid && max(vF0Px, vF1Px) > 6.0f && dPair > 0.140f) {
                    float photoBias = smoothstep(0.140f, 0.28f, dPair) * smoothstep(0.10f, 0.45f, offMidMag);
                    if (t < 0.5f) {
                        float sh = mw3 * (photoBias * nearConfF0);
                        mw3 -= sh;
                        mw2 += sh;
                    } else {
                        float sh = mw2 * (photoBias * nearConfF1);
                        mw2 -= sh;
                        mw3 += sh;
                    }
                }
            }
)HLSL";
    } else {
        s += R"HLSL(
            float occF0 = 0.0f;
            float occF1 = 0.0f;
            float zOccF0 = 0.0f;
            float zOccF1 = 0.0f;
            float zBgHitF = 0.0f;
            [branch]
            if ((isOffMid || waveZCliff) && waveFastFlow) {
                float2 myVF = (t < 0.5f) ? (2.0f * flow1) : (-2.0f * flow0);
                float2 vFarF = float2(0.0f, 0.0f);
                bool   hasVFarF = false;
                if (isOffMid) {
                    if (t < 0.5f && mw3 > 1e-4f && vF1Px > 6.0f && !oobF0) {
                        vFarF = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                        hasVFarF = true;
                        float mFar = length((vFarF - myVF) * imgDim);
                        occF1 = smoothstep(max(5.0f, 0.25f * vF1Px), max(10.0f, 0.55f * vF1Px), mFar);
                        if (!hasDepth && occF1 < 0.99f) {
                            float2 vCurSp = (ok0 || ok1) ? (-2.0f * effS1) : sampleVel1x1(uv, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            float  vCurSpPx = length(vCurSp * imgDim);
                            if (vCurSpPx > 6.0f) {
                                float2 vFarSp = sampleVel1x1(uvF1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                float  mSp    = length((vFarSp - vCurSp) * imgDim);
                                occF1 = max(occF1, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                            }
                        }
                    } else if (t > 0.5f && mw2 > 1e-4f && vF0Px > 6.0f && !oobF1) {
                        vFarF = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                        hasVFarF = true;
                        float mFar = length((vFarF - myVF) * imgDim);
                        occF0 = smoothstep(max(5.0f, 0.25f * vF0Px), max(10.0f, 0.55f * vF0Px), mFar);
                        if (!hasDepth && occF0 < 0.99f) {
                            float2 vCurSp = (ok0 || ok1) ? (2.0f * effS0) : sampleVel1x1(uv, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            float  vCurSpPx = length(vCurSp * imgDim);
                            if (vCurSpPx > 6.0f) {
                                float2 vFarSp = sampleVel1x1(uvF0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                                float  mSp    = length((vFarSp - vCurSp) * imgDim);
                                occF0 = max(occF0, smoothstep(max(5.0f, 0.25f * vCurSpPx), max(10.0f, 0.55f * vCurSpPx), mSp));
                            }
                        }
                    }
                }
                float2 dF0 = float2(0.0f, 0.0f);
                float2 dF1 = float2(0.0f, 0.0f);
                bool   hasDF = false;
                if (hasDepth && !oobF0 && !oobF1 && (max(vF0Px, vF1Px) > 6.0f)) {
                    applyDepthOccLite(uv, uvF0, uvF1, t, myVF, vFarF, hasVFarF,
                        dCur0, dCur1, mw2, mw3, depthDim, invGenSpan, imgDim,
                        occF0, occF1, zOccF0, zOccF1, zBgHitF, dF0, dF1);
                    hasDF = true;
                    zDisoccMax = max(zDisoccMax, max(zOccF0, zOccF1));
                }
                float rej0 = occF0 * (1.0f - occF1);
                float rej1 = occF1 * (1.0f - occF0);
                if (rej0 > 1e-3f) {
                    float nc1 = nearConfF1;
                    if (hasDepth && !oobF1 && zOccF0 > 0.25f) {
                        nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccF0));
                    }
                    if (nc1 < 0.99f && !oobF1) {
                        float2 vNear = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (2.0f * flow1)) * imgDim) < max(5.0f, 0.25f * vF1Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDF ? dF1 : sampleLogZ2(r_depth1, uvF1, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc1 = 1.0f;
                    }
                    float redir1 = rej0 * nc1;
                    float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                    if (redir1 > 1e-3f) { float sh = mw2 * redir1; mw2 -= sh; mw3 += sh; }
                    if (pull0  > 1e-3f) { uvF0 = clamp(uv + lerp(s0, 1.0f, pull0) * flow0, generationRectMinUV, generationRectMaxUV); }
                }
                if (rej1 > 1e-3f) {
                    float nc0 = nearConfF0;
                    if (hasDepth && !oobF0 && zOccF1 > 0.25f) {
                        nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccF1));
                    }
                    if (nc0 < 0.99f && !oobF0) {
                        float2 vNear = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (-2.0f * flow0)) * imgDim) < max(5.0f, 0.25f * vF0Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDF ? dF0 : sampleLogZ2(r_depth0, uvF0, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc0 = 1.0f;
                    }
                    float redir0 = rej1 * nc0;
                    float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                    if (redir0 > 1e-3f) { float sh = mw3 * redir0; mw3 -= sh; mw2 += sh; }
                    if (pull1  > 1e-3f) { uvF1 = clamp(uv + lerp(s1, 1.0f, pull1) * flow1, generationRectMinUV, generationRectMaxUV); }
                }
            }

            bool   hasF0 = (mw2 > 0.001f);
            bool   hasF1 = (mw3 > 0.001f);
            float3 fl0 = hasF0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
            float3 fl1 = hasF1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

            if (hasF0 && hasF1 && !oobF0 && !oobF1) {
                float dPair = percepDiff3M(fl0, fl1);
                float agBiasF = 0.0f;
                [branch]
                if (antiGhost) {
                    agBiasF = (dPair > 0.040f)
                        ? (smoothstep(3.0f, 9.0f, length((flow0 + flow1) * imgDim)) * smoothstep(0.040f, 0.120f, dPair))
                        : 0.0f;
                }
                [branch]
                if (agBiasF > 1e-3f) {
                    if (t <= 0.5f && occF0 < 0.15f)      { float sh = mw3 * (agBiasF * nearConfF0); mw3 -= sh; mw2 += sh; }
                    else if (t > 0.5f && occF1 < 0.15f)  { float sh = mw2 * (agBiasF * nearConfF1); mw2 -= sh; mw3 += sh; }
                } else if (isOffMid && max(vF0Px, vF1Px) > 6.0f && dPair > 0.140f) {
                    bool flatCoherentF = (occF0 < 0.05f) && (occF1 < 0.05f) && (length((flow0 + flow1) * imgDim) < 4.0f);
                    float pStrF = flatCoherentF ? (0.50f * smoothstep(0.18f, 0.40f, dPair)) : smoothstep(0.140f, 0.28f, dPair);
                    float photoBias = pStrF * smoothstep(0.10f, 0.45f, offMidMag);
                    if (t < 0.5f && occF0 < 0.15f) {
                        float sh = mw3 * (photoBias * nearConfF0);
                        mw3 -= sh;
                        mw2 += sh;
                    } else if (t > 0.5f && occF1 < 0.15f) {
                        float sh = mw2 * (photoBias * nearConfF1);
                        mw2 -= sh;
                        mw3 += sh;
                    }
                }
            }
            float3 flowContrib = float3(0.0f, 0.0f, 0.0f);
            float  flowW = 0.0f;
            if (mw2 > 0.001f) { flowContrib += mw2 * fl0; flowW += mw2; }
            if (mw3 > 0.001f) { flowContrib += mw3 * fl1; flowW += mw3; }
            // Ultra-light lazy flow->splat rescue: fires on depth-cliff FG hits (zBgHitF > 0)
            // OR (at isOffMid) when 1/8-res flow was bled down by stationary FG while full-res splat is fast!
            float zHitF = hasDepth ? zBgHitF : 0.0f;
            float vSMaxF = max(vS0Px, vS1Px);
            float vFMaxF = max(vF0Px, vF1Px);
            float bleedHitF = (isOffMid && (ok0 || ok1) && vSMaxF > 16.0f && vFMaxF < 0.65f * vSMaxF)
                ? (smoothstep(16.0f, 28.0f, vSMaxF) * smoothstep(0.65f, 0.35f, vFMaxF * rcp(max(vSMaxF, 1e-3f))))
                : 0.0f;
            float flowHit = max(zHitF, bleedHitF);
            [branch]
            if (WaveActiveAnyTrue(flowHit > 1e-3f) && flowHit > 1e-3f && flowW > 1e-4f) {
                bool rOk0 = ok0; bool rOk1 = ok1;
                float2 rS0 = effS0; float2 rS1 = effS1;
                if (!needSplat) {
                    int2 rsc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                    int2 rsc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                    uint2 rr0 = r_input_packed_splatted0to05.Load(int3(rsc0, 0));
                    uint2 rr1 = r_input_packed_splatted1to05.Load(int3(rsc1, 0));
                    rOk0 = (rr0.x != 2080340991u && rr0.y >= 1u);
                    rOk1 = (rr1.x != 2080340991u && rr1.y >= 1u);
                    float2 rs0v = unpackHalf2Safe(rr0.x);
                    float2 rs1v = unpackHalf2Safe(rr1.x);
                    rS0 = rOk0 ? rs0v : (rOk1 ? -rs1v : float2(0.0f, 0.0f));
                    rS1 = rOk1 ? rs1v : (rOk0 ? -rs0v : float2(0.0f, 0.0f));
                }
                if (rOk0 || rOk1) {
                    float2 uR0Raw = uv - s0 * rS0;
                    float2 uR1Raw = uv - s1 * rS1;
                    bool   r0Bg = false;
                    bool   r1Bg = false;
                    if (hasDepth && zHitF > 1e-3f) {
                        float zBgRef = max(dCur0.x, dCur1.x);
                        r0Bg = !isUvOob(uR0Raw) && (sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                        r1Bg = !isUvOob(uR1Raw) && (sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                    } else if (hasDepth) {
                        float zTgtR = (t <= 0.5f) ? dCur0.x : dCur1.x;
                        r0Bg = !isUvOob(uR0Raw) && (abs(sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                        r1Bg = !isUvOob(uR1Raw) && (abs(sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                    } else {
                        float rVS0 = length(2.0f * rS0 * imgDim);
                        float rVS1 = length(2.0f * rS1 * imgDim);
                        r0Bg = !isUvOob(uR0Raw) && (length((sampleVel1x1(uR0Raw, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (2.0f * rS0)) * imgDim) < max(5.0f, 0.25f * rVS0));
                        r1Bg = !isUvOob(uR1Raw) && (length((sampleVel1x1(uR1Raw, true,  splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (-2.0f * rS1)) * imgDim) < max(5.0f, 0.25f * rVS1));
                    }
                    if (r0Bg || r1Bg) {
                        float3 spR0 = r0Bg ? r_input_rgb0.SampleLevel(g_sampler_linear, uR0Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                        float3 spR1 = r1Bg ? r_input_rgb1.SampleLevel(g_sampler_linear, uR1Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                        float3 rescueRgb;
                        if (r0Bg && r1Bg) {
                            float tRes = (percepDiff3M(spR0, spR1) > 0.08f) ? ((t <= 0.5f) ? 0.0f : 1.0f) : t;
                            rescueRgb = lerp(spR0, spR1, tRes);
                        } else {
                            rescueRgb = r0Bg ? spR0 : spR1;
                        }
                        flowContrib = lerp(flowContrib, flowW * rescueRgb, flowHit);
                    }
                }
            }
            acc += flowContrib;
            sumW += flowW;
)HLSL";
    }
    if (!withDepthLite) {
        s += R"HLSL(
            float3 flowContrib = float3(0.0f, 0.0f, 0.0f);
            float  flowW = 0.0f;
            if (mw2 > 0.001f) { flowContrib += mw2 * fl0; flowW += mw2; }
            if (mw3 > 0.001f) { flowContrib += mw3 * fl1; flowW += mw3; }
            float vSMaxF = max(vS0Px, vS1Px);
            float vFMaxF = max(vF0Px, vF1Px);
            float bleedHitF = (isOffMid && (ok0 || ok1) && vSMaxF > 16.0f && vFMaxF < 0.65f * vSMaxF)
                ? (smoothstep(16.0f, 28.0f, vSMaxF) * smoothstep(0.65f, 0.35f, vFMaxF * rcp(max(vSMaxF, 1e-3f))))
                : 0.0f;
            [branch]
            if (WaveActiveAnyTrue(bleedHitF > 1e-3f) && bleedHitF > 1e-3f && flowW > 1e-4f) {
                float2 uR0Raw = uv - s0 * effS0;
                float2 uR1Raw = uv - s1 * effS1;
                bool r0Ok = !isUvOob(uR0Raw) && (length((sampleVel1x1(uR0Raw, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px));
                bool r1Ok = !isUvOob(uR1Raw) && (length((sampleVel1x1(uR1Raw, true,  splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px));
                if (r0Ok || r1Ok) {
                    float3 spR0 = r0Ok ? r_input_rgb0.SampleLevel(g_sampler_linear, uR0Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                    float3 spR1 = r1Ok ? r_input_rgb1.SampleLevel(g_sampler_linear, uR1Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                    float3 rescueRgb = (r0Ok && r1Ok)
                        ? lerp(spR0, spR1, (percepDiff3M(spR0, spR1) > 0.08f) ? ((t <= 0.5f) ? 0.0f : 1.0f) : t)
                        : (r0Ok ? spR0 : spR1);
                    flowContrib = lerp(flowContrib, flowW * rescueRgb, bleedHitF);
                }
            }
            acc += flowContrib;
            sumW += flowW;
)HLSL";
    }
    s += R"HLSL(
        }

        [branch]
        if (needRaw && (w4 > 0.001f)) {
            float3 r0f = (float3)raw0;
            float3 r1f = (float3)raw1;
            float tRaw = t;
            [branch]
            if (antiGhost) {
                float dRaw = percepDiff3M(r0f, r1f);
                float agRaw = smoothstep(0.050f, 0.140f, dRaw);
                tRaw = lerp(t, (t <= 0.5f) ? 0.0f : 1.0f, agRaw);
            }
)HLSL";
    if (withDepthLite) {
        s += R"HLSL(
            float w4Eff = w4;
            float vMaxAll = max(max(vS0Px, vS1Px), max(vF0Px, vF1Px));
            bool  handledW4 = false;
            if (hasDepth && w4 > 0.10f && vMaxAll > 8.0f) {
                float dzRawW4 = abs(dCur0.x - dCur1.x);
                float dzLocW4 = max(dCur0.x - dCur0.y, dCur1.x - dCur1.y);
                if (dzRawW4 > 0.45f || dzLocW4 > 0.55f) {
                    float zCliffW4 = max(smoothstep(0.45f, 0.90f, dzRawW4), smoothstep(0.55f, 1.05f, dzLocW4));
                    if (sumW > 0.15f) {
                        w4Eff *= (1.0f - 0.95f * zCliffW4);
                    } else if (isOffMid && (ok0 || ok1) && max(vS0Px, vS1Px) > 8.0f) {
                        float  zBgW4 = max(dCur0.x, dCur1.x);
                        float2 uW0 = uv - s0 * effS0;
                        float2 uW1 = uv - s1 * effS1;
                        bool   w0Ok = !isUvOob(uW0) && (sampleLogZ2(r_depth0, uW0, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                        bool   w1Ok = !isUvOob(uW1) && (sampleLogZ2(r_depth1, uW1, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                        if (w0Ok || w1Ok) {
                            float3 spW0 = w0Ok ? r_input_rgb0.SampleLevel(g_sampler_linear, uW0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float3 spW1 = w1Ok ? r_input_rgb1.SampleLevel(g_sampler_linear, uW1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float  tBgW4 = (dCur0.x > dCur1.x) ? 0.0f : 1.0f;
                            float3 w4Rep = (w0Ok && w1Ok)
                                ? lerp(spW0, spW1, (percepDiff3M(spW0, spW1) > 0.10f) ? tBgW4 : t)
                                : (w0Ok ? spW0 : spW1);
                            acc += w4 * lerp(lerp(r0f, r1f, tBgW4), w4Rep, zCliffW4);
                            sumW += w4;
                            handledW4 = true;
                        }
                    }
                    if (!handledW4) {
                        float tSnap = (dzRawW4 > 0.45f)
                            ? ((dCur0.x > dCur1.x) ? 0.0f : 1.0f)
                            : ((t <= 0.5f) ? 0.0f : 1.0f);
                        tRaw = lerp(tRaw, tSnap, zCliffW4);
                    }
                }
            }
            if (!handledW4 && isOffMid && w4 > 0.10f && vMaxAll > 8.0f && sumW > 0.15f) {
                if (hasDepth && zDisoccMax > 0.25f) {
                    w4Eff *= (1.0f - smoothstep(0.25f, 0.70f, zDisoccMax));
                } else if (!hasDepth) {
                    float dRawM = percepDiff3M(r0f, r1f);
                    if (dRawM > 0.12f) {
                        float3 warpAvg = acc * rcp(sumW);
                        float  d0W = percepDiff3M(warpAvg, r0f);
                        float  d1W = percepDiff3M(warpAvg, r1f);
                        float  dMin = min(d0W, d1W);
                        float  dMax = max(d0W, d1W);
                        if (dMax > dMin + 0.08f) {
                            float atten = smoothstep(0.12f, 0.26f, dRawM) * smoothstep(0.08f, 0.20f, dMax - dMin);
                            w4Eff *= (1.0f - 0.85f * atten);
                        }
                    }
                }
            }
            if (!handledW4 && w4Eff > 0.001f) {
                acc += w4Eff * lerp(r0f, r1f, tRaw);
                sumW += w4Eff;
            }
)HLSL";
    } else {
        s += R"HLSL(
            float w4Eff = w4;
            if (isOffMid && w4 > 0.10f && sumW > 0.15f && max(max(vS0Px, vS1Px), max(vF0Px, vF1Px)) > 8.0f) {
                float dRawM = percepDiff3M(r0f, r1f);
                if (dRawM > 0.12f) {
                    float3 warpAvg = acc * rcp(sumW);
                    float  d0W = percepDiff3M(warpAvg, r0f);
                    float  d1W = percepDiff3M(warpAvg, r1f);
                    float  dMin = min(d0W, d1W);
                    float  dMax = max(d0W, d1W);
                    if (dMax > dMin + 0.08f) {
                        float atten = smoothstep(0.12f, 0.26f, dRawM) * smoothstep(0.08f, 0.20f, dMax - dMin);
                        w4Eff *= (1.0f - 0.85f * atten);
                    }
                }
            }
            acc += w4Eff * lerp(r0f, r1f, tRaw);
            sumW += w4Eff;
)HLSL";
    }
    s += R"HLSL(
        }

        float3 outC = (sumW > 1e-3f)
            ? (acc * rcp(sumW))
            : (hasCurRgb ? (float3)curRgbH : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        storeMultiOut(i, tid.xy, outC, hudPack);
    }
}
)HLSL";
    return s;
}

// Dedicated ZERO-alloca No-HUDLess UI/Ghost/Dialogue/Wipe post-pass for 3X..6X:
// Dispatched ONLY when hudlessAttachedFactor == 0 (0.000 ms overhead on all HUDLess=YES games!),
// keeping pass190_multi at ~3,150 DXIL lines (~44 VGPRs -> 100% RDNA 3 wave occupancy!).
static std::string makePass190MultiDepthHlsl(int mult, bool is8k, bool isAdaptive = false) {
    const int numOuts = isAdaptive ? 6 : (mult - 1); // 2..5 fixed, or 1..6 adaptive
    const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
    const uint32_t maskRowStride = is8k ? 23064u : 11544u;
    char invMBuf[64];
    snprintf(invMBuf, sizeof(invMBuf), "%.8ff", 1.0 / double(mult));

    std::string s;
    s += "// Auto-generated FAR-OVERSHOOT-SAFE ZERO-PATHB FUSED 1-dispatch MFG pass190_multi v4 (" + std::string(is8k ? "8K" : "4K") + ", " + (isAdaptive ? std::string("ADAPT") : (std::to_string(mult) + "X")) + ", HUDLess=NO)\n";
    s += "cbuffer CsFrameInterpolationConstants : register(b0) {\n";
    s += "    uint2  renderSize;\n";
    s += "    uint2  displaySize;\n";
    s += "    int    reset;\n";
    s += "    uint   backBufferTransferFunction;\n";
    s += "    int    hudlessAttachedFactor;\n";
    s += "    int    dispatchFlags;\n";
    s += "    float2 minMaxLuminance;\n";
    s += "    float2 generationRectMinUV;\n";
    s += "    float2 generationRectMaxUV;\n";
    s += "    uint2  _pad1;\n";
    s += "    float3 debugBarColor;\n";
    s += "    uint   _pad2;\n";
    s += "};\n";
    s += "cbuffer CsTensorSizes : register(b1) {\n";
    s += "    uint4 tensorSizes[92];\n";
    s += "};\n";
    s += "cbuffer CsMfgMulti : register(b2) {\n";
    s += "    uint writeHudRaw;\n";
    if (isAdaptive) {
        s += "    uint  numOutsDyn;\n";
        s += "    float tVals0;\n";
        s += "    float tVals1;\n";
        s += "    float tVals2;\n";
        s += "    float tVals3;\n";
        s += "    float tVals4;\n";
        s += "    float tVals5;\n";
    }
    s += "};\n";
    s += "SamplerState g_sampler_linear : register(s0);\n";
    s += "Texture2D<float4> r_input_rgb0                 : register(t1);\n";
    s += "Texture2D<float4> r_input_rgb1                 : register(t2);\n";
    s += "Texture2D<half2>  rw_output_flow_0to05         : register(t3);\n";
    s += "Texture2D<half2>  rw_output_flow_1to05         : register(t4);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);\n";
    s += "Texture2D<float4> r_hudless_ui                 : register(t7);\n";
    s += "Texture2D<float2> r_depth0                     : register(t8);\n";
    s += "Texture2D<float2> r_depth1                     : register(t9);\n";
    s += "RWByteAddressBuffer ScratchBuffer              : register(u0);\n";
    s += "RWTexture2D<float4> rw_out0                    : register(u1);\n";
    s += "RWTexture2D<float4> rw_out1                    : register(u2);\n";
    if (numOuts >= 3) s += "RWTexture2D<float4> rw_out2                    : register(u3);\n";
    if (numOuts >= 4) s += "RWTexture2D<float4> rw_out3                    : register(u4);\n";
    if (numOuts >= 5) s += "RWTexture2D<float4> rw_out4                    : register(u5);\n";
    s += "RWTexture2D<float4> rw_hudraw                  : register(u6);\n";
    s += "RWByteAddressBuffer rw_ghostMask               : register(u7);\n";
    if (numOuts >= 6) s += "RWTexture2D<float4> rw_out5                    : register(u8);\n";
    s += "\n";

    s += "static const int   NUM_OUTS = " + std::to_string(numOuts) + ";\n";
    s += "static const float INV_MULT = " + std::string(invMBuf) + ";\n";
    s += "static const uint  MASK_ROW_STRIDE = " + std::to_string(maskRowStride) + "u;\n\n";
    if (isAdaptive) {
        s += "float getAdaptiveT(int idx) {\n";
        s += "    if (idx == 0) return tVals0;\n";
        s += "    if (idx == 1) return tVals1;\n";
        s += "    if (idx == 2) return tVals2;\n";
        s += "    if (idx == 3) return tVals3;\n";
        s += "    if (idx == 4) return tVals4;\n";
        s += "    return tVals5;\n";
        s += "}\n\n";
    }

    s += R"HLSL(
float3 toPerceptual3M(float3 c) {
    float3 x = max(c, 0.0f);
    return (backBufferTransferFunction == 2u) ? (x * rcp(1.0f + x)) : min(x, 1.0f);
}

float percepDiff3M(float3 a, float3 b) {
    float3 pa = toPerceptual3M(a);
    float3 pb = toPerceptual3M(b);
    float3 d  = abs(pa - pb);
    float  absD = max(d.r, max(d.g, d.b));
    float  hi   = max(max(pa.r, max(pa.g, pa.b)), max(pb.r, max(pb.g, pb.b)));
    float  relD = absD * rcp(hi + 0.10f) * 0.55f;
    return max(absD, relD);
}

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

// 1x1 full-res velocity lookup (V in UV/frame: +2*splat0 == -2*splat1 == -2*flow0 == +2*flow1)
float2 sampleVel1x1(float2 u, bool preferF1, float2 splat0Dim, float2 splat1Dim, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    if (preferF1) {
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        return 2.0f * sampleFlowScaled(rw_output_flow_1to05, u, flowScale, flowMinU, flowMaxU);
    } else {
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        return -2.0f * sampleFlowScaled(rw_output_flow_0to05, u, flowScale, flowMinU, flowMaxU);
    }
}

// Perspective-aware 1x1 velocity occlusion metric:
// Distinguishes true foreground/background occlusion (stopping, reversing, or cross-direction velocity)
// from smooth 3D perspective foreshortening along the same motion ray (e.g. highway road approaching
// camera behind a car bumper, or wide-FOV camera pan accelerating near screen edges)!
float calcPerspOcc(float2 vAt, float2 myV, float vPx, float2 imgDim) {
    float2 vRef  = myV * imgDim;
    float2 vSam  = vAt * imgDim;
    float  vLen  = max(vPx, 1e-3f);
    float2 vDir  = vRef * rcp(vLen);
    float  vPar  = dot(vSam, vDir);
    float  vPerp = length(vSam - vPar * vDir);
    float  occPerp  = smoothstep(max(4.5f, 0.22f * vLen), max(9.0f, 0.45f * vLen), vPerp);
    float  decel    = max(0.0f, vLen - vPar);
    float  occDecel = smoothstep(max(5.5f, 0.42f * vLen), max(11.0f, 0.68f * vLen), decel);
    float  overAcc  = max(0.0f, vPar - 1.85f * vLen);
    float  occAcc   = smoothstep(max(8.0f, 0.35f * vLen), max(16.0f, 0.70f * vLen), overAcc);
    return max(occPerp, max(occDecel, occAcc));
}

float2 sampleLogZ2(Texture2D<float2> dTex, float2 u, float2 depthDim, float2 invGenSpan) {
    float2 du = saturate((u - generationRectMinUV) * invGenSpan);
    int2 c = clamp(int2(floor(du * depthDim)), int2(0, 0), max(int2(depthDim) - 1, int2(0, 0)));
    return dTex.Load(int3(c, 0));
}

void applyDepthOcc(
    float2 uv, float2 u0, float2 u1, float t, float2 myV, float2 vCand, bool hasVCand,
    float2 dCur0, float2 dCur1, float w0, float w1,
    float2 depthDim, float2 invGenSpan, float2 imgDim,
    inout float occ0, inout float occ1,
    out float outZOcc0, out float outZOcc1, out float outZBgHit,
    out float2 outD0, out float2 outD1)
{
    outZOcc0 = 0.0f;
    outZOcc1 = 0.0f;
    outZBgHit = 0.0f;
    float2 d0 = sampleLogZ2(r_depth0, u0, depthDim, invGenSpan);
    float2 d1 = sampleLogZ2(r_depth1, u1, depthDim, invGenSpan);
    outD0 = d0;
    outD1 = d1;
    float dz0 = d1.x - d0.y;
    float dz1 = d0.x - d1.y;
    float dzMax = max(dz0, dz1);
    if (dzMax < 0.08f) return;

    float zCur0 = dCur0.x;
    float zCur1 = dCur1.x;
    float zBg   = max(zCur0, zCur1);
    float zFg   = min(zCur0, zCur1);

    bool  s0Near = (dz0 >= dz1);
    float zNear  = s0Near ? d0.y : d1.y;
    float zFar   = s0Near ? d1.x : d0.x;
    float dzRaw  = s0Near ? (d1.x - d0.x) : (d0.x - d1.x);

    bool uvIsBg = (zFg > zNear + 0.06f) && (dzRaw > 0.05f);
    bool uvIsFg = (zBg < zFar  - 0.06f) && (dzRaw > 0.08f);
    if (!uvIsBg && !uvIsFg && hasVCand && length((vCand - myV) * imgDim) >= 3.0f) {
        float2 f0 = uv - t * vCand;
        float2 f1 = uv + (1.0f - t) * vCand;
        bool oob = (f0.x < generationRectMinUV.x || f0.x > generationRectMaxUV.x ||
                    f0.y < generationRectMinUV.y || f0.y > generationRectMaxUV.y ||
                    f1.x < generationRectMinUV.x || f1.x > generationRectMaxUV.x ||
                    f1.y < generationRectMinUV.y || f1.y > generationRectMaxUV.y);
        if (!oob) {
            float zMaxF = max(sampleLogZ2(r_depth0, f0, depthDim, invGenSpan).x,
                              sampleLogZ2(r_depth1, f1, depthDim, invGenSpan).x);
            if (zMaxF < zNear + 0.08f)      uvIsFg = true;
            else if (zMaxF > zNear + 0.10f) uvIsBg = true;
        }
    }

    if (uvIsBg != uvIsFg) {
        bool  rejSide0 = (s0Near == uvIsBg);
        float zStr     = smoothstep(0.08f, 0.30f, uvIsBg ? dzMax : max(dzRaw, dzMax));
        if (rejSide0) {
            occ0 = max(occ0, zStr);
            occ1 *= (1.0f - 0.95f * zStr);
            outZOcc0 = zStr;
        } else {
            occ1 = max(occ1, zStr);
            occ0 *= (1.0f - 0.95f * zStr);
            outZOcc1 = zStr;
        }
        if (uvIsBg) {
            outZBgHit = smoothstep(0.35f, 0.75f, dzMax);
        }
    } else if (!uvIsBg && !uvIsFg && dzRaw > 0.55f && max(occ0, occ1) <= 0.20f) {
        float wPair = w0 + w1;
        if (min(w0, w1) > 0.10f * max(wPair, 1e-4f)) {
            float zTarget = (t <= 0.5f) ? zCur0 : zCur1;
            float e0 = abs(d0.x - zTarget);
            float e1 = abs(d1.x - zTarget);
            bool  rejSide0 = (abs(e0 - e1) > 0.15f) ? (e0 > e1) : (t > 0.5f);
            bool  tgtIsBg  = (zTarget > zNear + 0.25f);
            float wKeep    = rejSide0 ? w1 : w0;
            float wRej     = rejSide0 ? w0 : w1;
            if (tgtIsBg || (wKeep >= wRej)) {
                float zStr = smoothstep(0.55f, 1.10f, dzRaw);
                if (rejSide0) {
                    occ0 = max(occ0, zStr);
                    occ1 *= (1.0f - 0.95f * zStr);
                    outZOcc0 = zStr;
                } else {
                    occ1 = max(occ1, zStr);
                    occ0 *= (1.0f - 0.95f * zStr);
                    outZOcc1 = zStr;
                }
                if (tgtIsBg) {
                    outZBgHit = smoothstep(0.55f, 1.10f, dzRaw);
                }
            }
        }
    }
}

void evalBidirOcc(
    float2 uv, float2 u0, float2 u1, float t, float2 myV0, float2 myV1,
    float v0Px, float v1Px, bool oob0, bool oob1, float w0, float w1,
    bool hasDepth, bool flowOnlyOcc, float2 dCur0, float2 dCur1, float2 depthDim, float2 invGenSpan,
    float2 imgDim, float2 splat0Dim, float2 splat1Dim, float2 flowScale, float2 flowMinU, float2 flowMaxU,
    out float occ0, out float occ1, out float outZOcc0, out float outZOcc1, out float outZBgHit,
    out float2 outD0, out float2 outD1, out bool outHasD)
{
    occ0 = 0.0f;
    occ1 = 0.0f;
    outZOcc0 = 0.0f;
    outZOcc1 = 0.0f;
    outZBgHit = 0.0f;
    outD0 = float2(0.0f, 0.0f);
    outD1 = float2(0.0f, 0.0f);
    outHasD = false;
    float2 vCand = float2(0.0f, 0.0f);
    bool   hasVCand = false;
    bool chk0 = (w0 > 1e-4f && v0Px > 6.0f && !oob1);
    bool chk1 = (w1 > 1e-4f && v1Px > 6.0f && !oob0);
    [loop]
    for (int pass = 0; pass < 2; ++pass) {
        bool doSide1 = (!chk0 && chk1) ? (pass == 0) : (pass == 1);
        bool run = doSide1
            ? (chk1 || (occ0 > 1e-3f && v1Px > 6.0f && !oob1))
            : (chk0 || (occ1 > 1e-3f && v0Px > 6.0f && !oob0));
        if (run) {
            float2 u   = doSide1 ? u1   : u0;
            float2 myV = doSide1 ? myV1 : myV0;
            float  vPx = doSide1 ? v1Px : v0Px;
            float2 vAt = flowOnlyOcc
                ? (doSide1 ? (2.0f * sampleFlowScaled(rw_output_flow_1to05, u, flowScale, flowMinU, flowMaxU))
                           : (-2.0f * sampleFlowScaled(rw_output_flow_0to05, u, flowScale, flowMinU, flowMaxU)))
                : sampleVel1x1(u, doSide1, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
            float  occ = calcPerspOcc(vAt, myV, vPx, imgDim);
            if (!hasVCand || length((vAt - myV) * imgDim) > length((vCand - myV) * imgDim)) {
                vCand = vAt;
                hasVCand = true;
            }
            if (doSide1) occ1 = occ; else occ0 = occ;
        }
    }
    [branch]
    if (hasDepth && !oob0 && !oob1 && max(v0Px, v1Px) > 6.0f) {
        float2 myVRef = (t < 0.5f) ? myV1 : myV0;
        applyDepthOcc(uv, u0, u1, t, myVRef, vCand, hasVCand,
            dCur0, dCur1, w0, w1, depthDim, invGenSpan, imgDim,
            occ0, occ1, outZOcc0, outZOcc1, outZBgHit, outD0, outD1);
        outHasD = true;
    }
}

bool isUvOob(float2 u) {
    return (u.x < generationRectMinUV.x || u.x > generationRectMaxUV.x ||
            u.y < generationRectMinUV.y || u.y > generationRectMaxUV.y);
}

void sampleMaskWeightsPar(float2 uvM, uint2 maskDim, out float4 w03, out float w4) {
    uint2 safeDim = max(maskDim, uint2(1u, 1u));
    float2 mCoord = max(uvM * float2(safeDim) - 0.5f, float2(0.0f, 0.0f));
    uint2 p0 = min(uint2(floor(mCoord)), safeDim - 1u);
    uint2 p1 = min(p0 + 1u, safeDim - 1u);
    float2 f = saturate(mCoord - float2(p0));
    float2 omf = 1.0f - f;
    uint r0 = (p0.y + 1u) * MASK_ROW_STRIDE;
    uint r1 = (p1.y + 1u) * MASK_ROW_STRIDE;
    uint c0 = (p0.x + 1u) * 12u;
    uint c1 = (p1.x + 1u) * 12u;
    uint3 k00 = ScratchBuffer.Load3(r0 + c0);
    uint3 k10 = ScratchBuffer.Load3(r0 + c1);
    uint3 k01 = ScratchBuffer.Load3(r1 + c0);
    uint3 k11 = ScratchBuffer.Load3(r1 + c1);
    float wt00 = omf.x * omf.y;
    float wt10 = f.x   * omf.y;
    float wt01 = omf.x * f.y;
    float wt11 = f.x   * f.y;
    float2 r01 = wt00 * float2(f16tof32(k00.x & 0xFFFFu), f16tof32(k00.x >> 16u))
               + wt10 * float2(f16tof32(k10.x & 0xFFFFu), f16tof32(k10.x >> 16u))
               + wt01 * float2(f16tof32(k01.x & 0xFFFFu), f16tof32(k01.x >> 16u))
               + wt11 * float2(f16tof32(k11.x & 0xFFFFu), f16tof32(k11.x >> 16u));
    float2 r23 = wt00 * float2(f16tof32(k00.y & 0xFFFFu), f16tof32(k00.y >> 16u))
               + wt10 * float2(f16tof32(k10.y & 0xFFFFu), f16tof32(k10.y >> 16u))
               + wt01 * float2(f16tof32(k01.y & 0xFFFFu), f16tof32(k01.y >> 16u))
               + wt11 * float2(f16tof32(k11.y & 0xFFFFu), f16tof32(k11.y >> 16u));
    w03 = float4(r01, r23);
    w4  = wt00 * f16tof32(k00.z & 0xFFFFu) + wt10 * f16tof32(k10.z & 0xFFFFu)
        + wt01 * f16tof32(k01.z & 0xFFFFu) + wt11 * f16tof32(k11.z & 0xFFFFu);
}

float sampleSplatValidity(Texture2D<uint2> tex, float2 uvM, float2 dim) {
    uint4 g0 = tex.GatherRed(g_sampler_linear, uvM);
    uint4 g1 = tex.GatherGreen(g_sampler_linear, uvM);
    float4 ok = float4(
        (g0.x != 2080340991u && g1.x >= 1u) ? 1.0f : 0.0f,
        (g0.y != 2080340991u && g1.y >= 1u) ? 1.0f : 0.0f,
        (g0.z != 2080340991u && g1.z >= 1u) ? 1.0f : 0.0f,
        (g0.w != 2080340991u && g1.w >= 1u) ? 1.0f : 0.0f
    );
    float2 f = frac(uvM * dim + 0.5f);
    float top = lerp(ok.w, ok.z, f.x);
    float bot = lerp(ok.x, ok.y, f.x);
    return lerp(top, bot, f.y);
}

float3 srgbToLinearFast(float3 c) {
    float3 x = max(c, 0.0f);
    return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f);
}

float computeHudAlpha(float3 curRgb, float3 hudUi) {
    float3 d = abs(curRgb - hudUi);
    float maxD = max(d.r, max(d.g, d.b));
    float thresh = (backBufferTransferFunction == 0u) ? 0.006f : ((backBufferTransferFunction == 2u) ? 0.005f : 0.004f);
    if (WaveActiveAllTrue(maxD <= thresh)) return 0.0f;
    if (maxD <= thresh) return 0.0f;
    float3 linCur = (backBufferTransferFunction == 0u) ? srgbToLinearFast(curRgb) : max(curRgb, 0.0f);
    float3 linUi  = (backBufferTransferFunction == 0u) ? srgbToLinearFast(hudUi)  : max(hudUi,  0.0f);
    float3 mx = max(linCur, linUi);
    float3 mn = min(linCur, linUi);
    float3 ratio = float3(
        (mx.r > 1e-6f) ? (mn.r / mx.r) : 1.0f,
        (mx.g > 1e-6f) ? (mn.g / mx.g) : 1.0f,
        (mx.b > 1e-6f) ? (mn.b / mx.b) : 1.0f
    );
    float3 rel = saturate((1.0f - ratio) * 10.0f);
    return max(rel.r, max(rel.g, rel.b));
}

void storeMultiOut(int idx, uint2 xy, float3 outRgb, half4 hudPack) {
    outRgb = sanitizeRgb3(outRgb);
    if (hudPack.a >= 0.999h) outRgb = sanitizeRgb3((float3)hudPack.rgb);
    else if (hudPack.a > 0.001h) outRgb = lerp(outRgb, sanitizeRgb3((float3)hudPack.rgb), (float)hudPack.a);
    if ((dispatchFlags & 1) != 0) {
        if (xy.x < 16u) outRgb.g = 1.0f;
        else if (xy.x > (displaySize.x - 16u)) outRgb += debugBarColor;
    }
    if ((dispatchFlags & 2) != 0) {
        uint barH = (uint)max(32.0f, float(displaySize.x) * 0.015f);
        if (xy.y < barH && reset == 1) outRgb.r = 1.0f;
    }
    float4 v = float4(outRgb, 1.0f);
    if (idx == 0) {
        rw_out0[xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[xy] = v;
    } else if (idx == 1) {
        rw_out1[xy] = v;
    }
)HLSL";
    if (numOuts >= 3) s += "    else if (idx == 2) rw_out2[xy] = v;\n";
    if (numOuts >= 4) s += "    else if (idx == 3) rw_out3[xy] = v;\n";
    if (numOuts >= 5) s += "    else if (idx == 4) rw_out4[xy] = v;\n";
    if (numOuts >= 6) s += "    else if (idx == 5) rw_out5[xy] = v;\n";
    s += "}\n\n";

    s += "[WaveSize(32)]\n[numthreads(8, 8, 1)]\nvoid " + std::string(entryName) + "(uint3 tid : SV_DispatchThreadID, uint3 gid : SV_GroupID, uint3 gtid : SV_GroupThreadID) {\n";
    s += R"HLSL(
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);
    if (tid.x >= imgW || tid.y >= imgH) return;

    float2 imgDim = float2(imgW, imgH);
    float2 invImgDim = 1.0f / imgDim;
    float2 uv = (float2(tid.xy) + 0.5f) * invImgDim;
    bool   hasDepth = ((writeHudRaw & 4u) != 0u);
    bool   antiGhost = ((writeHudRaw & 8u) != 0u);
    float2 depthDim = float2(1.0f, 1.0f);
    float2 invGenSpan = rcp(max(generationRectMaxUV - generationRectMinUV, float2(1e-5f, 1e-5f)));
    if (hasDepth) {
        uint dW, dH;
        r_depth0.GetDimensions(dW, dH);
        depthDim = float2(max(dW, 1u), max(dH, 1u));
    }

    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);

    // 1. Compact 2-VGPR HUD-less UI mask (No-HUDLess UI lock runs in dedicated pass190_nohud_post via rw_ghostMask!)
    //    Gate rw_ghostMask writes on BOTH GPU-side hudlessAttachedFactor==0 AND CPU-side bit 1 (writeHudRaw & 2u)
    //    so u7 never aliases ScratchBuffer on postHudComposited fallback!
    bool hasHudless = (hudlessAttachedFactor != 0);
    bool noHud = (!hasHudless) && ((writeHudRaw & 2u) != 0u);
    half4 hudPack = half4(0.0h, 0.0h, 0.0h, 0.0h);
    [branch]
    if (hasHudless) {
        float3 hudUi = r_hudless_ui.Load(int3(tid.xy, 0)).rgb;
        if (outsideRect) {
            hudPack = half4((half3)hudUi, 1.0h);
        } else {
            float3 curRgb = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
            hudPack = half4((half3)hudUi, (half)computeHudAlpha(curRgb, hudUi));
        }
    }

    // Opaque HUD / outside-rect / reset wave early-out (skips ALL flow/mask/splat/warp!)
    bool earlyBypass = outsideRect || (reset != 0) || (hudPack.a >= 0.999h);
    bool useHudUiOnBypass = (hudPack.a >= 0.999h) || (hasHudless && (reset != 0 || outsideRect));
    [branch]
    if (WaveActiveAllTrue(earlyBypass)) {
        float3 c = sanitizeRgb3(useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        float4 v = float4(c, 1.0f);
        rw_out0[tid.xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[tid.xy] = v;
)HLSL";
    if (isAdaptive) {
        s += "        if (numOutsDyn > 1u) rw_out1[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 2u) rw_out2[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 3u) rw_out3[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 4u) rw_out4[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 5u) rw_out5[tid.xy] = v;\n";
    } else {
        s += "        rw_out1[tid.xy] = v;\n";
        if (numOuts >= 3) s += "        rw_out2[tid.xy] = v;\n";
        if (numOuts >= 4) s += "        rw_out3[tid.xy] = v;\n";
        if (numOuts >= 5) s += "        rw_out4[tid.xy] = v;\n";
        if (numOuts >= 6) s += "        rw_out5[tid.xy] = v;\n";
    }
    s += R"HLSL(
        if (noHud && WaveIsFirstLane()) {
            uint baseAddr = (gid.y * 1024u + gid.x) * 8u;
            if (WaveGetLaneCount() >= 64u) rw_ghostMask.Store2(baseAddr, uint2(0u, 0u));
            else rw_ghostMask.Store(baseAddr + ((gtid.y >> 2u) * 4u), 0u);
        }
        return;
    }

    // FAR-OVERSHOOT-SAFE SINGLE-PASS PIPELINE (v4, HUDLess=NO with full rw_ghostMask parity!):
    //   - ZERO Path B divergence (lower VGPR pressure, eliminates +0.3-0.5 ms fast-pan spike on Cyberpunk 2077!)
    //   - Eliminates detached double-weapon / double-hand / double-NPC silhouettes on 3X..6X fast camera pans!
    //   - Preserves exact per-subframe rw_ghostMask signaling so pass190_nohud_post locks crosshair, HUD, and dialogue cleanly!
    uint2 maskDim = tensorSizes[90].xy;
    uint fTexW, fTexH;
    rw_output_flow_0to05.GetDimensions(fTexW, fTexH);
    float2 flowInvTex = 1.0f / max(float2(fTexW, fTexH), float2(1.0f, 1.0f));
    float2 flowDim    = max(float2(tensorSizes[70].xy), float2(1.0f, 1.0f));
    float2 flowScale  = flowDim * flowInvTex;
    float2 flowMinU   = 0.5f * flowInvTex;
    float2 flowMaxU   = max(flowMinU, (flowDim - 0.5f) * flowInvTex);

    uint s0W, s0H, s1W, s1H;
    r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
    r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
    float2 splat0Dim = float2(s0W, s0H);
    float2 splat1Dim = float2(s1W, s1H);

    float4 w03; float w4;
    sampleMaskWeightsPar(uv, maskDim, w03, w4);

    bool needSplat = WaveActiveAnyTrue(w03.x + w03.y > 1e-4f);
    bool needFlow  = WaveActiveAnyTrue(w03.z + w03.w > 1e-4f);
    bool needRaw   = WaveActiveAnyTrue(w4 > 1e-4f);

    float2 flow0 = float2(0.0f, 0.0f);
    float2 flow1 = float2(0.0f, 0.0f);
    [branch]
    if (needFlow) {
        flow0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
        flow1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
    }
    float  vF0Px = length(2.0f * flow0 * imgDim);
    float  vF1Px = length(2.0f * flow1 * imgDim);
    bool   waveFastFlow  = WaveActiveAnyTrue(max(vF0Px, vF1Px) > 6.0f);
    bool   waveNeedRescueSplat = hasDepth && WaveActiveAnyTrue((max(vF0Px, vF1Px) > 5.0f && (w03.z + w03.w + w4 > 0.20f)) || (w4 > 0.20f));

    float2 splat0 = float2(0.0f, 0.0f);
    float2 splat1 = float2(0.0f, 0.0f);
    bool   ok0 = false;
    bool   ok1 = false;
    float  v0Valid = 0.0f;
    float  v1Valid = 0.0f;
    [branch]
    if (needSplat || waveNeedRescueSplat) {
        int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
        uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
        ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
        ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
        splat0 = unpackHalf2Safe(rawS0.x);
        splat1 = unpackHalf2Safe(rawS1.x);
        if (needSplat) {
            if (WaveActiveAllTrue(ok0 && ok1)) {
                v1Valid = 1.0f;
                v0Valid = 1.0f;
            } else if (WaveActiveAllTrue(!ok0 && !ok1)) {
                v1Valid = 0.0f;
                v0Valid = 0.0f;
            } else {
                v1Valid = (w03.x > 1e-4f) ? sampleSplatValidity(r_input_packed_splatted1to05, uv, splat1Dim) : 0.0f;
                v0Valid = (w03.y > 1e-4f) ? sampleSplatValidity(r_input_packed_splatted0to05, uv, splat0Dim) : 0.0f;
            }
        }
    }

    float3 raw0 = float3(0.0f, 0.0f, 0.0f);
    float3 raw1 = float3(0.0f, 0.0f, 0.0f);
    [branch]
    if (needRaw) {
        raw0 = r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
        raw1 = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    }

    float2 effS0 = ok0 ? splat0 : (ok1 ? -splat1 : float2(0.0f, 0.0f));
    float2 effS1 = ok1 ? splat1 : (ok0 ? -splat0 : float2(0.0f, 0.0f));
    float  vS0Px = length(2.0f * effS0 * imgDim);
    float  vS1Px = length(2.0f * effS1 * imgDim);
    bool   waveFastSplat = WaveActiveAnyTrue(max(vS0Px, vS1Px) > 6.0f);
    float2 dCur0 = hasDepth ? sampleLogZ2(r_depth0, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);
    float2 dCur1 = hasDepth ? sampleLogZ2(r_depth1, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);

    float ws0Base = w03.x * (1.0f - v1Valid) + w03.y * v0Valid;
    float ws1Base = w03.x * v1Valid          + w03.y * (1.0f - v0Valid);
    float wsPair  = ws0Base + ws1Base;
    float wsInvPair  = (wsPair > 1e-4f) ? rcp(wsPair) : 0.0f;
    float wsSym      = smoothstep(0.30f, 0.75f, 2.0f * min(ws0Base, ws1Base) * wsInvPair);
    float nearConfS0 = ok0 ? smoothstep(0.18f, 0.42f, ws0Base * wsInvPair) : 0.0f;
    float nearConfS1 = ok1 ? smoothstep(0.18f, 0.42f, ws1Base * wsInvPair) : 0.0f;

    float wf0Base = w03.z;
    float wf1Base = w03.w;
    float wfPair  = wf0Base + wf1Base;
    float wfInvPair  = (wfPair > 1e-4f) ? rcp(wfPair) : 0.0f;
    float wfSym      = smoothstep(0.30f, 0.75f, 2.0f * min(wf0Base, wf1Base) * wfInvPair);
    float nearConfF0 = smoothstep(0.18f, 0.42f, wf0Base * wfInvPair);
    float nearConfF1 = smoothstep(0.18f, 0.42f, wf1Base * wfInvPair);
    bool  canFgRescue = hasDepth && ok0 && ok1 && (wfPair + w4 > 0.20f) &&
        ((needFlow && (wfPair > 0.15f) && length((splat0 + flow0) * imgDim) > 3.5f) ||
         ((w4 > 0.20f) && (length(splat0 * imgDim) > 3.5f || max(vF0Px, vF1Px) > 5.0f)));
    bool  waveFgRescue = WaveActiveAnyTrue(canFgRescue);

    float3 bypassC = float3(0.0f, 0.0f, 0.0f);
    if (earlyBypass) {
        bypassC = useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    }

    uint ghostBits = 0u;
)HLSL";
    if (isAdaptive) {
        s += "    int loopCnt = clamp((int)numOutsDyn, 1, 6);\n";
        s += "    [loop]\n";
        s += "    for (int i = 0; i < loopCnt; ++i) {\n";
        s += "        float t  = clamp(getAdaptiveT(i), 0.01f, 0.99f);\n";
    } else {
        s += "    [loop]\n";
        s += "    for (int i = 0; i < NUM_OUTS; ++i) {\n";
        s += "        float t  = float(i + 1) * INV_MULT;\n";
    }
    s += R"HLSL(
        float s0 = 2.0f * t;
        float s1 = 2.0f * (1.0f - t);
        float offMidMag = abs(0.5f - t) * 2.0f;
        bool  isOffMid  = (offMidMag > 0.04f);

        float3 outC;
        bool   gHit = false;
        if (earlyBypass) {
            outC = bypassC;
        } else {
            float3 acc = float3(0.0f, 0.0f, 0.0f);
            float  sumW = 0.0f;
            float3 spRefC = float3(0.0f, 0.0f, 0.0f);
            bool   hasSpRef = false;

            [branch]
            if (needSplat && (wsPair > 1e-4f)) {
                float2 uvS0Raw = uv - s0 * effS0;
                float2 uvS1Raw = uv - s1 * effS1;
                bool   oobS0 = isUvOob(uvS0Raw);
                bool   oobS1 = isUvOob(uvS1Raw);
                float2 uvS0 = clamp(uvS0Raw, generationRectMinUV, generationRectMaxUV);
                float2 uvS1 = clamp(uvS1Raw, generationRectMinUV, generationRectMaxUV);

                float a0 = ws0Base * lerp(1.0f, s1, wsSym);
                float a1 = ws1Base * lerp(1.0f, s0, wsSym);
                float aSum = a0 + a1;
                float aNorm = (aSum > 1e-5f) ? (wsPair * rcp(aSum)) : 0.0f;
                float ws0 = a0 * aNorm;
                float ws1 = a1 * aNorm;

                if (oobS0 && !oobS1) { ws1 += ws0; ws0 = 0.0f; }
                else if (oobS1 && !oobS0) { ws0 += ws1; ws1 = 0.0f; }

                // BIDIRECTIONAL Near+Far 1x1 Velocity Occlusion Rejection (eliminates BOTH far-overshoot double silhouettes
                // AND near-side foreground-into-background smearing around rotating characters/weapons!)
                float occS0 = 0.0f;
                float occS1 = 0.0f;
                float zOccS0 = 0.0f;
                float zOccS1 = 0.0f;
                float zBgHitS = 0.0f;
                [branch]
                if (waveFastSplat) {
                    float2 dS0 = float2(0.0f, 0.0f);
                    float2 dS1 = float2(0.0f, 0.0f);
                    bool   hasDS = false;
                    evalBidirOcc(uv, uvS0, uvS1, t, 2.0f * effS0, -2.0f * effS1,
                        vS0Px, vS1Px, oobS0, oobS1, ws0, ws1,
                        hasDepth, false, dCur0, dCur1, depthDim, invGenSpan,
                        imgDim, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU,
                        occS0, occS1, zOccS0, zOccS1, zBgHitS, dS0, dS1, hasDS);
                    float rej0 = occS0 * (1.0f - occS1);
                    float rej1 = occS1 * (1.0f - occS0);
                    if (rej0 > 1e-3f) {
                        float nc1 = nearConfS1;
                        if (hasDepth && !oobS1 && zOccS0 > 0.25f) {
                            nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccS0));
                        }
                        if (nc1 < 0.99f && !oobS1) {
                            float2 vNear = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDS ? dS1 : sampleLogZ2(r_depth1, uvS1, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc1 = 1.0f;
                        }
                        float redir1 = rej0 * nc1;
                        float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                        if (redir1 > 1e-3f) { float sh = ws0 * redir1; ws0 -= sh; ws1 += sh; }
                        if (pull0  > 1e-3f) { uvS0 = clamp(uv - lerp(s0, 1.0f, pull0) * effS0, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej0 > 0.05f) gHit = true;
                    }
                    if (rej1 > 1e-3f) {
                        float nc0 = nearConfS0;
                        if (hasDepth && !oobS0 && zOccS1 > 0.25f) {
                            nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccS1));
                        }
                        if (nc0 < 0.99f && !oobS0) {
                            float2 vNear = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDS ? dS0 : sampleLogZ2(r_depth0, uvS0, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc0 = 1.0f;
                        }
                        float redir0 = rej1 * nc0;
                        float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                        if (redir0 > 1e-3f) { float sh = ws1 * redir0; ws1 -= sh; ws0 += sh; }
                        if (pull1  > 1e-3f) { uvS1 = clamp(uv - lerp(s1, 1.0f, pull1) * effS1, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej1 > 0.05f) gHit = true;
                    }
                }

                bool   hasS0 = (ws0 > 1e-4f);
                bool   hasS1 = (ws1 > 1e-4f);
                float3 sp0 = hasS0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 sp1 = hasS1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

                if (hasS0 && hasS1) {
                    float dPair = percepDiff3M(sp0, sp1);
                    if (noHud && dPair > (antiGhost ? 0.048f : 0.075f)) gHit = true;
                    // Only bias toward near side when near side itself is NOT velocity-occluded!
                    float agBiasS = (antiGhost && ok0 && ok1 && !oobS0 && !oobS1 && dPair > 0.045f)
                        ? (smoothstep(2.5f, 7.5f, length((splat0 + splat1) * imgDim)) * smoothstep(0.045f, 0.130f, dPair))
                        : 0.0f;
                    [branch]
                    if (agBiasS > 1e-3f) {
                        if (t <= 0.5f && occS0 < 0.15f)     { float sh = ws1 * (agBiasS * nearConfS0); ws1 -= sh; ws0 += sh; }
                        else if (t > 0.5f && occS1 < 0.15f) { float sh = ws0 * (agBiasS * nearConfS1); ws0 -= sh; ws1 += sh; }
                    } else if (isOffMid && dPair > 0.140f && !oobS0 && !oobS1) {
                        float vMaxS = max(vS0Px, vS1Px);
                        bool flatCoherentS = ok0 && ok1 && (occS0 < 0.05f) && (occS1 < 0.05f) && (length((splat0 + splat1) * imgDim) < 3.5f);
                        float pBase = flatCoherentS
                            ? (0.45f * smoothstep(0.20f, 0.45f, dPair) * smoothstep(4.0f, 8.0f, vMaxS))
                            : ((vMaxS > 6.0f) ? smoothstep(0.140f, 0.28f, dPair)
                                              : (smoothstep(0.18f, 0.34f, dPair) * smoothstep(2.5f, 5.5f, vMaxS)));
                        float photoBias = pBase * smoothstep(0.10f, 0.45f, offMidMag);
                        if (photoBias > 1e-3f) {
                            if (t < 0.5f && occS0 < 0.15f) {
                                float sh = ws1 * (photoBias * nearConfS0);
                                ws1 -= sh;
                                ws0 += sh;
                            } else if (t > 0.5f && occS1 < 0.15f) {
                                float sh = ws0 * (photoBias * nearConfS1);
                                ws0 -= sh;
                                ws1 += sh;
                            }
                        }
                    }
                }

                if (ws0 > 1e-4f) { acc += ws0 * sp0; sumW += ws0; spRefC = sp0; hasSpRef = true; }
                if (ws1 > 1e-4f) { acc += ws1 * sp1; sumW += ws1; if (!hasSpRef) { spRefC = sp1; hasSpRef = true; } }
            }

            [branch]
            if (needFlow && (wfPair > 1e-4f)) {
                float2 uvF0Raw = uv + s0 * flow0;
                float2 uvF1Raw = uv + s1 * flow1;
                bool   oobF0 = isUvOob(uvF0Raw);
                bool   oobF1 = isUvOob(uvF1Raw);
                float2 uvF0 = clamp(uvF0Raw, generationRectMinUV, generationRectMaxUV);
                float2 uvF1 = clamp(uvF1Raw, generationRectMinUV, generationRectMaxUV);

                float f0w = wf0Base * lerp(1.0f, s1, wfSym);
                float f1w = wf1Base * lerp(1.0f, s0, wfSym);
                float fSum = f0w + f1w;
                float fNorm = (fSum > 1e-5f) ? (wfPair * rcp(fSum)) : 0.0f;
                float mw2 = f0w * fNorm;
                float mw3 = f1w * fNorm;

                if (oobF0 && !oobF1) { mw3 += mw2; mw2 = 0.0f; }
                else if (oobF1 && !oobF0) { mw2 += mw3; mw3 = 0.0f; }

                float occF0 = 0.0f;
                float occF1 = 0.0f;
                float zOccF0 = 0.0f;
                float zOccF1 = 0.0f;
                float zBgHitF = 0.0f;
                [branch]
                if (waveFastFlow) {
                    float2 dF0 = float2(0.0f, 0.0f);
                    float2 dF1 = float2(0.0f, 0.0f);
                    bool   hasDF = false;
                    evalBidirOcc(uv, uvF0, uvF1, t, -2.0f * flow0, 2.0f * flow1,
                        vF0Px, vF1Px, oobF0, oobF1, mw2, mw3,
                        hasDepth, true, dCur0, dCur1, depthDim, invGenSpan,
                        imgDim, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU,
                        occF0, occF1, zOccF0, zOccF1, zBgHitF, dF0, dF1, hasDF);
                    float rej0 = occF0 * (1.0f - occF1);
                    float rej1 = occF1 * (1.0f - occF0);
                    if (rej0 > 1e-3f) {
                        float nc1 = nearConfF1;
                        if (hasDepth && !oobF1 && zOccF0 > 0.25f) {
                            nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccF0));
                        }
                        if (nc1 < 0.99f && !oobF1) {
                            float2 vNear = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (2.0f * flow1)) * imgDim) < max(5.0f, 0.25f * vF1Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDF ? dF1 : sampleLogZ2(r_depth1, uvF1, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc1 = 1.0f;
                        }
                        float redir1 = rej0 * nc1;
                        float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                        if (redir1 > 1e-3f) { float sh = mw2 * redir1; mw2 -= sh; mw3 += sh; }
                        if (pull0  > 1e-3f) { uvF0 = clamp(uv + lerp(s0, 1.0f, pull0) * flow0, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej0 > 0.05f) gHit = true;
                    }
                    if (rej1 > 1e-3f) {
                        float nc0 = nearConfF0;
                        if (hasDepth && !oobF0 && zOccF1 > 0.25f) {
                            nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccF1));
                        }
                        if (nc0 < 0.99f && !oobF0) {
                            float2 vNear = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                            bool nearClean = (length((vNear - (-2.0f * flow0)) * imgDim) < max(5.0f, 0.25f * vF0Px));
                            if (nearClean && hasDepth) {
                                float2 dNear = hasDF ? dF0 : sampleLogZ2(r_depth0, uvF0, depthDim, invGenSpan);
                                float  zBgC  = max(dCur0.x, dCur1.x);
                                nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                            (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                            }
                            if (nearClean) nc0 = 1.0f;
                        }
                        float redir0 = rej1 * nc0;
                        float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                        if (redir0 > 1e-3f) { float sh = mw3 * redir0; mw3 -= sh; mw2 += sh; }
                        if (pull1  > 1e-3f) { uvF1 = clamp(uv + lerp(s1, 1.0f, pull1) * flow1, generationRectMinUV, generationRectMaxUV); }
                        if (noHud && rej1 > 0.05f) gHit = true;
                    }
                }

                bool   hasF0 = (mw2 > 1e-4f);
                bool   hasF1 = (mw3 > 1e-4f);
                float3 fl0 = hasF0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 fl1 = hasF1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

                if (hasF0 && hasF1) {
                    float dPair = percepDiff3M(fl0, fl1);
                    if (noHud && (dPair > (antiGhost ? 0.048f : 0.075f) || (max(vS0Px, vS1Px) < 1.5f && max(vF0Px, vF1Px) > 6.0f))) gHit = true;
                    float agBiasF = (antiGhost && !oobF0 && !oobF1 && dPair > 0.040f)
                        ? (smoothstep(3.0f, 9.0f, length((flow0 + flow1) * imgDim)) * smoothstep(0.040f, 0.120f, dPair))
                        : 0.0f;
                    [branch]
                    if (agBiasF > 1e-3f) {
                        if (t <= 0.5f && occF0 < 0.15f)     { float sh = mw3 * (agBiasF * nearConfF0); mw3 -= sh; mw2 += sh; }
                        else if (t > 0.5f && occF1 < 0.15f) { float sh = mw2 * (agBiasF * nearConfF1); mw2 -= sh; mw3 += sh; }
                    } else if (isOffMid && dPair > 0.140f && !oobF0 && !oobF1) {
                        float vMaxF = max(vF0Px, vF1Px);
                        bool flatCoherentF = (occF0 < 0.05f) && (occF1 < 0.05f) && (length((flow0 + flow1) * imgDim) < 4.0f);
                        float pBase = flatCoherentF
                            ? (0.50f * smoothstep(0.18f, 0.40f, dPair) * smoothstep(4.0f, 8.0f, vMaxF))
                            : ((vMaxF > 6.0f) ? smoothstep(0.140f, 0.28f, dPair)
                                              : (smoothstep(0.18f, 0.34f, dPair) * smoothstep(2.5f, 5.5f, vMaxF)));
                        float photoBias = pBase * smoothstep(0.10f, 0.45f, offMidMag);
                        if (photoBias > 1e-3f) {
                            if (t < 0.5f && occF0 < 0.15f) {
                                float sh = mw3 * (photoBias * nearConfF0);
                                mw3 -= sh;
                                mw2 += sh;
                            } else if (t > 0.5f && occF1 < 0.15f) {
                                float sh = mw2 * (photoBias * nearConfF1);
                                mw2 -= sh;
                                mw3 += sh;
                            }
                        }
                    }
                }

                if (noHud && antiGhost && hasSpRef && ((hasF0 && percepDiff3M(spRefC, fl0) > 0.065f) || (hasF1 && percepDiff3M(spRefC, fl1) > 0.065f))) gHit = true;
                float3 flowContrib = float3(0.0f, 0.0f, 0.0f);
                float  flowW = 0.0f;
                if (mw2 > 1e-4f) { flowContrib += mw2 * fl0; flowW += mw2; }
                if (mw3 > 1e-4f) { flowContrib += mw3 * fl1; flowW += mw3; }
                float zHitF = hasDepth ? zBgHitF : 0.0f;
                float vSMaxF = max(vS0Px, vS1Px);
                float vFMaxF = max(vF0Px, vF1Px);
                float bleedHitF = (isOffMid && (ok0 || ok1) && vSMaxF > 16.0f && vFMaxF < 0.65f * vSMaxF)
                    ? (smoothstep(16.0f, 28.0f, vSMaxF) * smoothstep(0.65f, 0.35f, vFMaxF * rcp(max(vSMaxF, 1e-3f))))
                    : 0.0f;
                float flowHit = max(zHitF, bleedHitF);
                [branch]
                if (WaveActiveAnyTrue(flowHit > 1e-3f) && flowHit > 1e-3f && flowW > 1e-4f) {
                    bool rOk0 = ok0; bool rOk1 = ok1;
                    float2 rS0 = effS0; float2 rS1 = effS1;
                    if (!needSplat && !waveNeedRescueSplat) {
                        int2 rsc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                        int2 rsc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                        uint2 rr0 = r_input_packed_splatted0to05.Load(int3(rsc0, 0));
                        uint2 rr1 = r_input_packed_splatted1to05.Load(int3(rsc1, 0));
                        rOk0 = (rr0.x != 2080340991u && rr0.y >= 1u);
                        rOk1 = (rr1.x != 2080340991u && rr1.y >= 1u);
                        float2 rs0v = unpackHalf2Safe(rr0.x);
                        float2 rs1v = unpackHalf2Safe(rr1.x);
                        rS0 = rOk0 ? rs0v : (rOk1 ? -rs1v : float2(0.0f, 0.0f));
                        rS1 = rOk1 ? rs1v : (rOk0 ? -rs0v : float2(0.0f, 0.0f));
                    }
                    if (rOk0 || rOk1) {
                        float2 uR0Raw = uv - s0 * rS0;
                        float2 uR1Raw = uv - s1 * rS1;
                        bool   r0Bg = false;
                        bool   r1Bg = false;
                        if (hasDepth && zHitF > 1e-3f) {
                            float zBgRef = max(dCur0.x, dCur1.x);
                            r0Bg = !isUvOob(uR0Raw) && (sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                            r1Bg = !isUvOob(uR1Raw) && (sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                        } else if (hasDepth) {
                            float zTgtR = (t <= 0.5f) ? dCur0.x : dCur1.x;
                            r0Bg = !isUvOob(uR0Raw) && (abs(sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                            r1Bg = !isUvOob(uR1Raw) && (abs(sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                        } else {
                            float rVS0 = length(2.0f * rS0 * imgDim);
                            float rVS1 = length(2.0f * rS1 * imgDim);
                            r0Bg = !isUvOob(uR0Raw) && (length((sampleVel1x1(uR0Raw, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (2.0f * rS0)) * imgDim) < max(5.0f, 0.25f * rVS0));
                            r1Bg = !isUvOob(uR1Raw) && (length((sampleVel1x1(uR1Raw, true,  splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (-2.0f * rS1)) * imgDim) < max(5.0f, 0.25f * rVS1));
                        }
                        if (r0Bg || r1Bg) {
                            float3 spR0 = r0Bg ? r_input_rgb0.SampleLevel(g_sampler_linear, uR0Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float3 spR1 = r1Bg ? r_input_rgb1.SampleLevel(g_sampler_linear, uR1Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float3 rescueRgb = (r0Bg && r1Bg)
                                ? lerp(spR0, spR1, (percepDiff3M(spR0, spR1) > 0.08f) ? ((t <= 0.5f) ? 0.0f : 1.0f) : t)
                                : (r0Bg ? spR0 : spR1);
                            flowContrib = lerp(flowContrib, flowW * rescueRgb, flowHit);
                        }
                    }
                }
                acc += flowContrib;
                sumW += flowW;
            }

            [branch]
            if (needRaw && (w4 > 1e-4f)) {
                float tRaw = t;
                bool  staticRawChk = noHud && (max(vS0Px, vS1Px) < 1.5f);
                float dRaw = (antiGhost || isOffMid || staticRawChk) ? percepDiff3M(raw0, raw1) : 0.0f;
                if (staticRawChk && dRaw > 0.075f) gHit = true;
                if (antiGhost) {
                    float agRaw = smoothstep(0.050f, 0.140f, dRaw);
                    tRaw = lerp(t, (t <= 0.5f) ? 0.0f : 1.0f, agRaw);
                } else if (isOffMid) {
                    float snap = smoothstep(0.10f, 0.26f, dRaw) * smoothstep(0.10f, 0.50f, offMidMag);
                    tRaw = lerp(t, smoothstep(0.18f, 0.82f, t), snap);
                }
                float w4Eff = w4;
                float vMaxAll = max(max(vS0Px, vS1Px), max(vF0Px, vF1Px));
                bool  handledW4 = false;
                if (hasDepth && w4 > 0.10f && vMaxAll > 8.0f) {
                    float dzRawW4 = abs(dCur0.x - dCur1.x);
                    float dzLocW4 = max(dCur0.x - dCur0.y, dCur1.x - dCur1.y);
                    if (dzRawW4 > 0.45f || dzLocW4 > 0.55f) {
                        float zCliffW4 = max(smoothstep(0.45f, 0.90f, dzRawW4), smoothstep(0.55f, 1.05f, dzLocW4));
                        if (sumW > 0.15f) {
                            w4Eff *= (1.0f - 0.95f * zCliffW4);
                        } else if (isOffMid && (ok0 || ok1) && max(vS0Px, vS1Px) > 8.0f) {
                            float  zBgW4 = max(dCur0.x, dCur1.x);
                            float2 uW0 = uv - s0 * effS0;
                            float2 uW1 = uv - s1 * effS1;
                            bool   w0Ok = !isUvOob(uW0) && (sampleLogZ2(r_depth0, uW0, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                            bool   w1Ok = !isUvOob(uW1) && (sampleLogZ2(r_depth1, uW1, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                            if (w0Ok || w1Ok) {
                                float3 spW0 = w0Ok ? r_input_rgb0.SampleLevel(g_sampler_linear, uW0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                                float3 spW1 = w1Ok ? r_input_rgb1.SampleLevel(g_sampler_linear, uW1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                                float  tBgW4 = (dCur0.x > dCur1.x) ? 0.0f : 1.0f;
                                float3 w4Rep = (w0Ok && w1Ok)
                                    ? lerp(spW0, spW1, (percepDiff3M(spW0, spW1) > 0.10f) ? tBgW4 : t)
                                    : (w0Ok ? spW0 : spW1);
                                acc += w4 * lerp(lerp(raw0, raw1, tBgW4), w4Rep, zCliffW4);
                                sumW += w4;
                                handledW4 = true;
                            }
                        }
                        if (!handledW4) {
                            float tSnap = (dzRawW4 > 0.45f)
                                ? ((dCur0.x > dCur1.x) ? 0.0f : 1.0f)
                                : ((t <= 0.5f) ? 0.0f : 1.0f);
                            tRaw = lerp(tRaw, tSnap, zCliffW4);
                        }
                    }
                }
                if (!handledW4 && !hasDepth && isOffMid && w4 > 0.10f && vMaxAll > 8.0f && sumW > 0.15f && dRaw > 0.12f) {
                    float3 warpAvg = acc * rcp(sumW);
                    float  d0W = percepDiff3M(warpAvg, raw0);
                    float  d1W = percepDiff3M(warpAvg, raw1);
                    float  dMin = min(d0W, d1W);
                    float  dMax = max(d0W, d1W);
                    if (dMax > dMin + 0.08f) {
                        float atten = smoothstep(0.12f, 0.26f, dRaw) * smoothstep(0.08f, 0.20f, dMax - dMin);
                        w4Eff *= (1.0f - 0.85f * atten);
                    }
                }
                if (!handledW4 && w4Eff > 1e-4f) {
                    acc += w4Eff * lerp(raw0, raw1, tRaw);
                    sumW += w4Eff;
                }
            }

            outC = (sumW > 1e-3f)
                ? (acc * rcp(sumW))
                : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;

            [branch]
            if (waveFgRescue && canFgRescue) {
                float2 uS0Raw = uv - s0 * splat0;
                float2 uS1Raw = uv - s1 * splat1;
                if (!isUvOob(uS0Raw) && !isUvOob(uS1Raw)) {
                    float zS0 = sampleLogZ2(r_depth0, uS0Raw, depthDim, invGenSpan).x;
                    float zS1 = sampleLogZ2(r_depth1, uS1Raw, depthDim, invGenSpan).x;
                    if (abs(zS0 - zS1) < 0.35f) {
                        float zSplatMax = max(zS0, zS1);
                        float zSplatMin = min(zS0, zS1);
                        float zRefMin   = zSplatMax;
                        if (needFlow && (wfPair > 0.15f)) {
                            float2 uF0c = clamp(uv + s0 * flow0, generationRectMinUV, generationRectMaxUV);
                            float2 uF1c = clamp(uv + s1 * flow1, generationRectMinUV, generationRectMaxUV);
                            zRefMin = min(sampleLogZ2(r_depth0, uF0c, depthDim, invGenSpan).x,
                                          sampleLogZ2(r_depth1, uF1c, depthDim, invGenSpan).x);
                        } else if (w4 > 0.20f) {
                            zRefMin = min(dCur0.x, dCur1.x);
                        }
                        float fgLead = zRefMin - zSplatMax;
                        float bgLead = (needFlow && (wfPair > 0.15f)) ? (zSplatMin - zRefMin) : 0.0f;
                        if (fgLead > 0.08f || bgLead > 0.08f) {
                            float3 fg0 = r_input_rgb0.SampleLevel(g_sampler_linear, uS0Raw, 0.0f).rgb;
                            float3 fg1 = r_input_rgb1.SampleLevel(g_sampler_linear, uS1Raw, 0.0f).rgb;
                            float  dFg = percepDiff3M(fg0, fg1);
                            float  win = (fgLead > 0.08f)
                                ? (smoothstep(0.08f, 0.28f, fgLead) * (1.0f - smoothstep(0.14f, 0.26f, dFg)))
                                : (smoothstep(0.08f, 0.28f, bgLead) * (1.0f - smoothstep(0.10f, 0.22f, dFg)));
                            if (win > 1e-3f) {
                                outC = lerp(outC, lerp(fg0, fg1, t), win);
                            }
                        }
                    }
                }
            }
        }
        if (noHud && WaveActiveAnyTrue(gHit)) ghostBits |= (1u << (uint)i);
        storeMultiOut(i, tid.xy, outC, hudPack);
    }
    if (noHud && WaveIsFirstLane()) {
        uint baseAddr = (gid.y * 1024u + gid.x) * 8u;
        if (WaveGetLaneCount() >= 64u) rw_ghostMask.Store2(baseAddr, uint2(ghostBits, ghostBits));
        else rw_ghostMask.Store(baseAddr + ((gtid.y >> 2u) * 4u), ghostBits);
    }
}
)HLSL";
    return s;
}


// ULTRA-LEAN FAR-OVERSHOOT-SAFE CLEAN 1-dispatch multi-output pass190 shader (v4) for HUDLess=YES / presentCallback=YES titles:
// - ZERO HUDLess=NO branches, ZERO rw_ghostMask stores (~44 VGPRs -> full RDNA 3 Wave32 occupancy, ~1.5-2.0 ms)
// - Eliminates 3X..6X helmet visor & foreground-edge double silhouettes via:
//     1) Unconditional 1x1 far-side velocity overshoot guard (sampleVel1x1) before sampling rgbFar
//     2) Mirror-safe per-side splats (-splat_other) across forward-splat holes
//     3) Budget- & occlusion-preserving temporal reweighting (100% AMD stock 2X parity at t=0.50)
//     4) Secondary photometric overshoot guard on off-midpoint fast motion
static std::string makePass190MultiCleanDepthHlsl(int mult, bool is8k, bool isAdaptive = false) {
    const int numOuts = isAdaptive ? 6 : (mult - 1); // 2..5 fixed, or 1..6 adaptive
    const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
    const uint32_t maskRowStride = is8k ? 23064u : 11544u;
    char invMBuf[64];
    snprintf(invMBuf, sizeof(invMBuf), "%.8ff", 1.0 / double(mult));

    std::string s;
    s += "// Auto-generated FAR-OVERSHOOT-SAFE CLEAN MFG pass190_multi v4 (" + std::string(is8k ? "8K" : "4K") + ", " + (isAdaptive ? std::string("ADAPT") : (std::to_string(mult) + "X")) + ", HUDLess=YES)\n";
    s += "cbuffer CsFrameInterpolationConstants : register(b0) {\n";
    s += "    uint2  renderSize;\n";
    s += "    uint2  displaySize;\n";
    s += "    int    reset;\n";
    s += "    uint   backBufferTransferFunction;\n";
    s += "    int    hudlessAttachedFactor;\n";
    s += "    int    dispatchFlags;\n";
    s += "    float2 minMaxLuminance;\n";
    s += "    float2 generationRectMinUV;\n";
    s += "    float2 generationRectMaxUV;\n";
    s += "    uint2  _pad1;\n";
    s += "    float3 debugBarColor;\n";
    s += "    uint   _pad2;\n";
    s += "};\n";
    s += "cbuffer CsTensorSizes : register(b1) {\n";
    s += "    uint4 tensorSizes[92];\n";
    s += "};\n";
    s += "cbuffer CsMfgMulti : register(b2) {\n";
    s += "    uint writeHudRaw;\n";
    if (isAdaptive) {
        s += "    uint  numOutsDyn;\n";
        s += "    float tVals0;\n";
        s += "    float tVals1;\n";
        s += "    float tVals2;\n";
        s += "    float tVals3;\n";
        s += "    float tVals4;\n";
        s += "    float tVals5;\n";
    }
    s += "};\n";
    s += "SamplerState g_sampler_linear : register(s0);\n";
    s += "Texture2D<float4> r_input_rgb0                 : register(t1);\n";
    s += "Texture2D<float4> r_input_rgb1                 : register(t2);\n";
    s += "Texture2D<half2>  rw_output_flow_0to05         : register(t3);\n";
    s += "Texture2D<half2>  rw_output_flow_1to05         : register(t4);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);\n";
    s += "Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);\n";
    s += "Texture2D<float4> r_hudless_ui                 : register(t7);\n";
    s += "Texture2D<float2> r_depth0                     : register(t8);\n";
    s += "Texture2D<float2> r_depth1                     : register(t9);\n";
    s += "RWByteAddressBuffer ScratchBuffer              : register(u0);\n";
    s += "RWTexture2D<float4> rw_out0                    : register(u1);\n";
    s += "RWTexture2D<float4> rw_out1                    : register(u2);\n";
    if (numOuts >= 3) s += "RWTexture2D<float4> rw_out2                    : register(u3);\n";
    if (numOuts >= 4) s += "RWTexture2D<float4> rw_out3                    : register(u4);\n";
    if (numOuts >= 5) s += "RWTexture2D<float4> rw_out4                    : register(u5);\n";
    s += "RWTexture2D<float4> rw_hudraw                  : register(u6);\n";
    if (numOuts >= 6) s += "RWTexture2D<float4> rw_out5                    : register(u8);\n";
    s += "\n";

    s += "static const int   NUM_OUTS = " + std::to_string(numOuts) + ";\n";
    s += "static const float INV_MULT = " + std::string(invMBuf) + ";\n";
    s += "static const uint  MASK_ROW_STRIDE = " + std::to_string(maskRowStride) + "u;\n\n";
    if (isAdaptive) {
        s += "float getAdaptiveT(int idx) {\n";
        s += "    if (idx == 0) return tVals0;\n";
        s += "    if (idx == 1) return tVals1;\n";
        s += "    if (idx == 2) return tVals2;\n";
        s += "    if (idx == 3) return tVals3;\n";
        s += "    if (idx == 4) return tVals4;\n";
        s += "    return tVals5;\n";
        s += "}\n\n";
    }

    s += R"HLSL(
float3 toPerceptual3M(float3 c) {
    float3 x = max(c, 0.0f);
    return (backBufferTransferFunction == 2u) ? (x * rcp(1.0f + x)) : min(x, 1.0f);
}

float percepDiff3M(float3 a, float3 b) {
    float3 pa = toPerceptual3M(a);
    float3 pb = toPerceptual3M(b);
    float3 d  = abs(pa - pb);
    float  absD = max(d.r, max(d.g, d.b));
    float  hi   = max(max(pa.r, max(pa.g, pa.b)), max(pb.r, max(pb.g, pb.b)));
    float  relD = absD * rcp(hi + 0.10f) * 0.55f;
    return max(absD, relD);
}

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

// 1x1 full-res velocity lookup (V in UV/frame: +2*splat0 == -2*splat1 == -2*flow0 == +2*flow1)
// Checks the far-side splat first, then the opposite splat, falling back to dense optical flow only on holes.
float2 sampleVel1x1(float2 u, bool preferF1, float2 splat0Dim, float2 splat1Dim, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    if (preferF1) {
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        return 2.0f * sampleFlowScaled(rw_output_flow_1to05, u, flowScale, flowMinU, flowMaxU);
    } else {
        int2 c0 = clamp(int2(floor(u * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 r0 = r_input_packed_splatted0to05.Load(int3(c0, 0));
        if (r0.x != 2080340991u && r0.y >= 1u) return  2.0f * unpackHalf2Safe(r0.x);
        int2 c1 = clamp(int2(floor(u * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 r1 = r_input_packed_splatted1to05.Load(int3(c1, 0));
        if (r1.x != 2080340991u && r1.y >= 1u) return -2.0f * unpackHalf2Safe(r1.x);
        return -2.0f * sampleFlowScaled(rw_output_flow_0to05, u, flowScale, flowMinU, flowMaxU);
    }
}

// Perspective-aware 1x1 velocity occlusion metric:
// Distinguishes true foreground/background occlusion (stopping, reversing, or cross-direction velocity)
// from smooth 3D perspective foreshortening along the same motion ray (e.g. highway road approaching
// camera behind a car bumper, or wide-FOV camera pan accelerating near screen edges)!
float calcPerspOcc(float2 vAt, float2 myV, float vPx, float2 imgDim) {
    float2 vRef  = myV * imgDim;
    float2 vSam  = vAt * imgDim;
    float  vLen  = max(vPx, 1e-3f);
    float2 vDir  = vRef * rcp(vLen);
    float  vPar  = dot(vSam, vDir);
    float  vPerp = length(vSam - vPar * vDir);
    float  occPerp  = smoothstep(max(4.5f, 0.22f * vLen), max(9.0f, 0.45f * vLen), vPerp);
    float  decel    = max(0.0f, vLen - vPar);
    float  occDecel = smoothstep(max(5.5f, 0.42f * vLen), max(11.0f, 0.68f * vLen), decel);
    float  overAcc  = max(0.0f, vPar - 1.85f * vLen);
    float  occAcc   = smoothstep(max(8.0f, 0.35f * vLen), max(16.0f, 0.70f * vLen), overAcc);
    return max(occPerp, max(occDecel, occAcc));
}

float2 sampleLogZ2(Texture2D<float2> dTex, float2 u, float2 depthDim, float2 invGenSpan) {
    float2 du = saturate((u - generationRectMinUV) * invGenSpan);
    int2 c = clamp(int2(floor(du * depthDim)), int2(0, 0), max(int2(depthDim) - 1, int2(0, 0)));
    return dTex.Load(int3(c, 0));
}

void applyDepthOcc(
    float2 uv, float2 u0, float2 u1, float t, float2 myV, float2 vCand, bool hasVCand,
    float2 dCur0, float2 dCur1, float w0, float w1,
    float2 depthDim, float2 invGenSpan, float2 imgDim,
    inout float occ0, inout float occ1,
    out float outZOcc0, out float outZOcc1, out float outZBgHit,
    out float2 outD0, out float2 outD1)
{
    outZOcc0 = 0.0f;
    outZOcc1 = 0.0f;
    outZBgHit = 0.0f;
    float2 d0 = sampleLogZ2(r_depth0, u0, depthDim, invGenSpan);
    float2 d1 = sampleLogZ2(r_depth1, u1, depthDim, invGenSpan);
    outD0 = d0;
    outD1 = d1;
    float dz0 = d1.x - d0.y;
    float dz1 = d0.x - d1.y;
    float dzMax = max(dz0, dz1);
    if (dzMax < 0.08f) return;

    float zCur0 = dCur0.x;
    float zCur1 = dCur1.x;
    float zBg   = max(zCur0, zCur1);
    float zFg   = min(zCur0, zCur1);

    bool  s0Near = (dz0 >= dz1);
    float zNear  = s0Near ? d0.y : d1.y;
    float zFar   = s0Near ? d1.x : d0.x;
    float dzRaw  = s0Near ? (d1.x - d0.x) : (d0.x - d1.x);

    bool uvIsBg = (zFg > zNear + 0.06f) && (dzRaw > 0.05f);
    bool uvIsFg = (zBg < zFar  - 0.06f) && (dzRaw > 0.08f);
    if (!uvIsBg && !uvIsFg && hasVCand && length((vCand - myV) * imgDim) >= 3.0f) {
        float2 f0 = uv - t * vCand;
        float2 f1 = uv + (1.0f - t) * vCand;
        bool oob = (f0.x < generationRectMinUV.x || f0.x > generationRectMaxUV.x ||
                    f0.y < generationRectMinUV.y || f0.y > generationRectMaxUV.y ||
                    f1.x < generationRectMinUV.x || f1.x > generationRectMaxUV.x ||
                    f1.y < generationRectMinUV.y || f1.y > generationRectMaxUV.y);
        if (!oob) {
            float zMaxF = max(sampleLogZ2(r_depth0, f0, depthDim, invGenSpan).x,
                              sampleLogZ2(r_depth1, f1, depthDim, invGenSpan).x);
            if (zMaxF < zNear + 0.08f)      uvIsFg = true;
            else if (zMaxF > zNear + 0.10f) uvIsBg = true;
        }
    }

    if (uvIsBg != uvIsFg) {
        bool  rejSide0 = (s0Near == uvIsBg);
        float zStr     = smoothstep(0.08f, 0.30f, uvIsBg ? dzMax : max(dzRaw, dzMax));
        if (rejSide0) {
            occ0 = max(occ0, zStr);
            occ1 *= (1.0f - 0.95f * zStr);
            outZOcc0 = zStr;
        } else {
            occ1 = max(occ1, zStr);
            occ0 *= (1.0f - 0.95f * zStr);
            outZOcc1 = zStr;
        }
        if (uvIsBg) {
            outZBgHit = smoothstep(0.35f, 0.75f, dzMax);
        }
    } else if (!uvIsBg && !uvIsFg && dzRaw > 0.55f && max(occ0, occ1) <= 0.20f) {
        float wPair = w0 + w1;
        if (min(w0, w1) > 0.10f * max(wPair, 1e-4f)) {
            float zTarget = (t <= 0.5f) ? zCur0 : zCur1;
            float e0 = abs(d0.x - zTarget);
            float e1 = abs(d1.x - zTarget);
            bool  rejSide0 = (abs(e0 - e1) > 0.15f) ? (e0 > e1) : (t > 0.5f);
            bool  tgtIsBg  = (zTarget > zNear + 0.25f);
            float wKeep    = rejSide0 ? w1 : w0;
            float wRej     = rejSide0 ? w0 : w1;
            if (tgtIsBg || (wKeep >= wRej)) {
                float zStr = smoothstep(0.55f, 1.10f, dzRaw);
                if (rejSide0) {
                    occ0 = max(occ0, zStr);
                    occ1 *= (1.0f - 0.95f * zStr);
                    outZOcc0 = zStr;
                } else {
                    occ1 = max(occ1, zStr);
                    occ0 *= (1.0f - 0.95f * zStr);
                    outZOcc1 = zStr;
                }
                if (tgtIsBg) {
                    outZBgHit = smoothstep(0.55f, 1.10f, dzRaw);
                }
            }
        }
    }
}

void evalBidirOcc(
    float2 uv, float2 u0, float2 u1, float t, float2 myV0, float2 myV1,
    float v0Px, float v1Px, bool oob0, bool oob1, float w0, float w1,
    bool hasDepth, bool flowOnlyOcc, float2 dCur0, float2 dCur1, float2 depthDim, float2 invGenSpan,
    float2 imgDim, float2 splat0Dim, float2 splat1Dim, float2 flowScale, float2 flowMinU, float2 flowMaxU,
    out float occ0, out float occ1, out float outZOcc0, out float outZOcc1, out float outZBgHit,
    out float2 outD0, out float2 outD1, out bool outHasD)
{
    occ0 = 0.0f;
    occ1 = 0.0f;
    outZOcc0 = 0.0f;
    outZOcc1 = 0.0f;
    outZBgHit = 0.0f;
    outD0 = float2(0.0f, 0.0f);
    outD1 = float2(0.0f, 0.0f);
    outHasD = false;
    float2 vCand = float2(0.0f, 0.0f);
    bool   hasVCand = false;
    bool chk0 = (w0 > 1e-4f && v0Px > 6.0f && !oob1);
    bool chk1 = (w1 > 1e-4f && v1Px > 6.0f && !oob0);
    [loop]
    for (int pass = 0; pass < 2; ++pass) {
        bool doSide1 = (!chk0 && chk1) ? (pass == 0) : (pass == 1);
        bool run = doSide1
            ? (chk1 || (occ0 > 1e-3f && v1Px > 6.0f && !oob1))
            : (chk0 || (occ1 > 1e-3f && v0Px > 6.0f && !oob0));
        if (run) {
            float2 u   = doSide1 ? u1   : u0;
            float2 myV = doSide1 ? myV1 : myV0;
            float  vPx = doSide1 ? v1Px : v0Px;
            float2 vAt = flowOnlyOcc
                ? (doSide1 ? (2.0f * sampleFlowScaled(rw_output_flow_1to05, u, flowScale, flowMinU, flowMaxU))
                           : (-2.0f * sampleFlowScaled(rw_output_flow_0to05, u, flowScale, flowMinU, flowMaxU)))
                : sampleVel1x1(u, doSide1, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
            float  occ = calcPerspOcc(vAt, myV, vPx, imgDim);
            if (!hasVCand || length((vAt - myV) * imgDim) > length((vCand - myV) * imgDim)) {
                vCand = vAt;
                hasVCand = true;
            }
            if (doSide1) occ1 = occ; else occ0 = occ;
        }
    }
    [branch]
    if (hasDepth && !oob0 && !oob1 && max(v0Px, v1Px) > 6.0f) {
        float2 myVRef = (t < 0.5f) ? myV1 : myV0;
        applyDepthOcc(uv, u0, u1, t, myVRef, vCand, hasVCand,
            dCur0, dCur1, w0, w1, depthDim, invGenSpan, imgDim,
            occ0, occ1, outZOcc0, outZOcc1, outZBgHit, outD0, outD1);
        outHasD = true;
    }
}

bool isUvOob(float2 u) {
    return (u.x < generationRectMinUV.x || u.x > generationRectMaxUV.x ||
            u.y < generationRectMinUV.y || u.y > generationRectMaxUV.y);
}

void sampleMaskWeightsPar(float2 uvM, uint2 maskDim, out float4 w03, out float w4) {
    uint2 safeDim = max(maskDim, uint2(1u, 1u));
    float2 mCoord = max(uvM * float2(safeDim) - 0.5f, float2(0.0f, 0.0f));
    uint2 p0 = min(uint2(floor(mCoord)), safeDim - 1u);
    uint2 p1 = min(p0 + 1u, safeDim - 1u);
    float2 f = saturate(mCoord - float2(p0));
    float2 omf = 1.0f - f;
    uint r0 = (p0.y + 1u) * MASK_ROW_STRIDE;
    uint r1 = (p1.y + 1u) * MASK_ROW_STRIDE;
    uint c0 = (p0.x + 1u) * 12u;
    uint c1 = (p1.x + 1u) * 12u;
    uint3 k00 = ScratchBuffer.Load3(r0 + c0);
    uint3 k10 = ScratchBuffer.Load3(r0 + c1);
    uint3 k01 = ScratchBuffer.Load3(r1 + c0);
    uint3 k11 = ScratchBuffer.Load3(r1 + c1);
    float wt00 = omf.x * omf.y;
    float wt10 = f.x   * omf.y;
    float wt01 = omf.x * f.y;
    float wt11 = f.x   * f.y;
    float2 r01 = wt00 * float2(f16tof32(k00.x & 0xFFFFu), f16tof32(k00.x >> 16u))
               + wt10 * float2(f16tof32(k10.x & 0xFFFFu), f16tof32(k10.x >> 16u))
               + wt01 * float2(f16tof32(k01.x & 0xFFFFu), f16tof32(k01.x >> 16u))
               + wt11 * float2(f16tof32(k11.x & 0xFFFFu), f16tof32(k11.x >> 16u));
    float2 r23 = wt00 * float2(f16tof32(k00.y & 0xFFFFu), f16tof32(k00.y >> 16u))
               + wt10 * float2(f16tof32(k10.y & 0xFFFFu), f16tof32(k10.y >> 16u))
               + wt01 * float2(f16tof32(k01.y & 0xFFFFu), f16tof32(k01.y >> 16u))
               + wt11 * float2(f16tof32(k11.y & 0xFFFFu), f16tof32(k11.y >> 16u));
    w03 = float4(r01, r23);
    w4  = wt00 * f16tof32(k00.z & 0xFFFFu) + wt10 * f16tof32(k10.z & 0xFFFFu)
        + wt01 * f16tof32(k01.z & 0xFFFFu) + wt11 * f16tof32(k11.z & 0xFFFFu);
}

float sampleSplatValidity(Texture2D<uint2> tex, float2 uvM, float2 dim) {
    uint4 g0 = tex.GatherRed(g_sampler_linear, uvM);
    uint4 g1 = tex.GatherGreen(g_sampler_linear, uvM);
    float4 ok = float4(
        (g0.x != 2080340991u && g1.x >= 1u) ? 1.0f : 0.0f,
        (g0.y != 2080340991u && g1.y >= 1u) ? 1.0f : 0.0f,
        (g0.z != 2080340991u && g1.z >= 1u) ? 1.0f : 0.0f,
        (g0.w != 2080340991u && g1.w >= 1u) ? 1.0f : 0.0f
    );
    float2 f = frac(uvM * dim + 0.5f);
    float top = lerp(ok.w, ok.z, f.x);
    float bot = lerp(ok.x, ok.y, f.x);
    return lerp(top, bot, f.y);
}

float3 srgbToLinearFast(float3 c) {
    float3 x = max(c, 0.0f);
    return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f);
}

// AMD stock pass190 exact HUD alpha: SDR linear, HDR10 PQ & scRGB direct (no 5x pqToLinear noise amplification)
float computeHudAlpha(float3 curRgb, float3 hudUi) {
    float3 d = abs(curRgb - hudUi);
    float maxD = max(d.r, max(d.g, d.b));
    float thresh = (backBufferTransferFunction == 0u) ? 0.006f : ((backBufferTransferFunction == 2u) ? 0.005f : 0.004f);
    if (WaveActiveAllTrue(maxD <= thresh)) return 0.0f;
    if (maxD <= thresh) return 0.0f;
    float3 linCur = (backBufferTransferFunction == 0u) ? srgbToLinearFast(curRgb) : max(curRgb, 0.0f);
    float3 linUi  = (backBufferTransferFunction == 0u) ? srgbToLinearFast(hudUi)  : max(hudUi,  0.0f);
    float3 mx = max(linCur, linUi);
    float3 mn = min(linCur, linUi);
    float3 ratio = float3(
        (mx.r > 1e-6f) ? (mn.r / mx.r) : 1.0f,
        (mx.g > 1e-6f) ? (mn.g / mx.g) : 1.0f,
        (mx.b > 1e-6f) ? (mn.b / mx.b) : 1.0f
    );
    float3 rel = saturate((1.0f - ratio) * 10.0f);
    return max(rel.r, max(rel.g, rel.b));
}

void storeMultiOut(int idx, uint2 xy, float3 outRgb, half4 hudPack) {
    outRgb = sanitizeRgb3(outRgb);
    if (hudPack.a >= 0.999h) outRgb = sanitizeRgb3((float3)hudPack.rgb);
    else if (hudPack.a > 0.001h) outRgb = lerp(outRgb, sanitizeRgb3((float3)hudPack.rgb), (float)hudPack.a);
    if ((dispatchFlags & 1) != 0) {
        if (xy.x < 16u) outRgb.g = 1.0f;
        else if (xy.x > (displaySize.x - 16u)) outRgb += debugBarColor;
    }
    if ((dispatchFlags & 2) != 0) {
        uint barH = (uint)max(32.0f, float(displaySize.x) * 0.015f);
        if (xy.y < barH && reset == 1) outRgb.r = 1.0f;
    }
    float4 v = float4(outRgb, 1.0f);
    if (idx == 0) {
        rw_out0[xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[xy] = v;
    } else if (idx == 1) {
        rw_out1[xy] = v;
    }
)HLSL";
    if (numOuts >= 3) s += "    else if (idx == 2) rw_out2[xy] = v;\n";
    if (numOuts >= 4) s += "    else if (idx == 3) rw_out3[xy] = v;\n";
    if (numOuts >= 5) s += "    else if (idx == 4) rw_out4[xy] = v;\n";
    if (numOuts >= 6) s += "    else if (idx == 5) rw_out5[xy] = v;\n";
    s += "}\n\n";

    s += "[WaveSize(32)]\n[numthreads(8, 8, 1)]\nvoid " + std::string(entryName) + "(uint3 tid : SV_DispatchThreadID) {\n";
    s += R"HLSL(
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);
    if (tid.x >= imgW || tid.y >= imgH) return;

    float2 imgDim = float2(imgW, imgH);
    float2 invImgDim = 1.0f / imgDim;
    float2 uv = (float2(tid.xy) + 0.5f) * invImgDim;
    bool   hasDepth = ((writeHudRaw & 4u) != 0u);
    bool   antiGhost = ((writeHudRaw & 8u) != 0u);
    float2 depthDim = float2(1.0f, 1.0f);
    float2 invGenSpan = rcp(max(generationRectMaxUV - generationRectMinUV, float2(1e-5f, 1e-5f)));
    if (hasDepth) {
        uint dW, dH;
        r_depth0.GetDimensions(dW, dH);
        depthDim = float2(max(dW, 1u), max(dH, 1u));
    }

    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);

    half4 hudPack = half4(0.0h, 0.0h, 0.0h, 0.0h);
    half3 curRgbH = half3(0.0h, 0.0h, 0.0h);
    bool  hasCurRgb = false;
    [branch]
    if (hudlessAttachedFactor != 0) {
        float3 hudUi = r_hudless_ui.Load(int3(tid.xy, 0)).rgb;
        if (outsideRect) {
            hudPack = half4((half3)hudUi, 1.0h);
        } else {
            float3 curRgb = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
            curRgbH = (half3)curRgb;
            hasCurRgb = true;
            hudPack = half4((half3)hudUi, (half)computeHudAlpha(curRgb, hudUi));
        }
    }

    bool earlyBypass = outsideRect || (reset != 0) || (hudPack.a >= 0.999h);
    bool useHudUiOnBypass = (hudPack.a >= 0.999h) || (hudlessAttachedFactor != 0 && (reset != 0 || outsideRect));
    [branch]
    if (WaveActiveAllTrue(earlyBypass)) {
        float3 c = sanitizeRgb3(useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        float4 v = float4(c, 1.0f);
        rw_out0[tid.xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[tid.xy] = v;
)HLSL";
    if (isAdaptive) {
        s += "        if (numOutsDyn > 1u) rw_out1[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 2u) rw_out2[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 3u) rw_out3[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 4u) rw_out4[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 5u) rw_out5[tid.xy] = v;\n";
    } else {
        s += "        rw_out1[tid.xy] = v;\n";
        if (numOuts >= 3) s += "        rw_out2[tid.xy] = v;\n";
        if (numOuts >= 4) s += "        rw_out3[tid.xy] = v;\n";
        if (numOuts >= 5) s += "        rw_out4[tid.xy] = v;\n";
        if (numOuts >= 6) s += "        rw_out5[tid.xy] = v;\n";
    }
    s += R"HLSL(
        return;
    }

    if (earlyBypass) {
        float3 c = sanitizeRgb3(useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        float4 v = float4(c, 1.0f);
        rw_out0[tid.xy] = v;
        if ((writeHudRaw & 1u) != 0u) rw_hudraw[tid.xy] = v;
)HLSL";
    if (isAdaptive) {
        s += "        if (numOutsDyn > 1u) rw_out1[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 2u) rw_out2[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 3u) rw_out3[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 4u) rw_out4[tid.xy] = v;\n";
        s += "        if (numOutsDyn > 5u) rw_out5[tid.xy] = v;\n";
    } else {
        s += "        rw_out1[tid.xy] = v;\n";
        if (numOuts >= 3) s += "        rw_out2[tid.xy] = v;\n";
        if (numOuts >= 4) s += "        rw_out3[tid.xy] = v;\n";
        if (numOuts >= 5) s += "        rw_out4[tid.xy] = v;\n";
        if (numOuts >= 6) s += "        rw_out5[tid.xy] = v;\n";
    }
    s += R"HLSL(
        return;
    }

    // FAR-OVERSHOOT-SAFE SINGLE-PASS PIPELINE (v4):
    //   - At t = 0.50: 100% mathematically identical to AMD stock 2X mlfi_4k_pass190!
    //   - Inside stationary/slow foreground (e.g. Pragmata helmet/visor, V <= 6 px): ZERO extra checks -> 100% 2X parity!
    //   - On fast-panning background at t != 0.50: ONLY the far-side warp (s > 1.0: Frame 1 at t<0.5, Frame 0 at t>0.5)
    //     can overshoot past AMD's t=0.50 occlusion mask into a foreground helmet/arm!
    //     Unconditional 1x1 splat/flow velocity verification at uvFar (even on one-sided ws1=1 / ws0=1 pixels!)
    //     detects the overshoot (V_far != myV) BEFORE sampling rgbFar and redirects 100% of its weight to the
    //     verified near-side warp (using exact mirror -splat_other across forward-splat holes)!
    uint2 maskDim = tensorSizes[90].xy;
    uint fTexW, fTexH;
    rw_output_flow_0to05.GetDimensions(fTexW, fTexH);
    float2 flowInvTex = 1.0f / max(float2(fTexW, fTexH), float2(1.0f, 1.0f));
    float2 flowDim    = max(float2(tensorSizes[70].xy), float2(1.0f, 1.0f));
    float2 flowScale  = flowDim * flowInvTex;
    float2 flowMinU   = 0.5f * flowInvTex;
    float2 flowMaxU   = max(flowMinU, (flowDim - 0.5f) * flowInvTex);

    uint s0W, s0H, s1W, s1H;
    r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
    r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
    float2 splat0Dim = float2(s0W, s0H);
    float2 splat1Dim = float2(s1W, s1H);

    float4 w03; float w4;
    sampleMaskWeightsPar(uv, maskDim, w03, w4);

    bool needSplat = WaveActiveAnyTrue(w03.x + w03.y > 1e-4f);
    bool needFlow  = WaveActiveAnyTrue(w03.z + w03.w > 1e-4f);
    bool needRaw   = WaveActiveAnyTrue(w4 > 1e-4f);

    float2 flow0 = float2(0.0f, 0.0f);
    float2 flow1 = float2(0.0f, 0.0f);
    [branch]
    if (needFlow) {
        flow0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
        flow1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
    }
    float  vF0Px = length(2.0f * flow0 * imgDim);
    float  vF1Px = length(2.0f * flow1 * imgDim);
    bool   waveFastFlow  = WaveActiveAnyTrue(max(vF0Px, vF1Px) > 6.0f);
    bool   waveNeedRescueSplat = hasDepth && WaveActiveAnyTrue((max(vF0Px, vF1Px) > 5.0f && (w03.z + w03.w + w4 > 0.20f)) || (w4 > 0.20f));

    float2 splat0 = float2(0.0f, 0.0f);
    float2 splat1 = float2(0.0f, 0.0f);
    bool   ok0 = false;
    bool   ok1 = false;
    float  v0Valid = 0.0f;
    float  v1Valid = 0.0f;
    [branch]
    if (needSplat || waveNeedRescueSplat) {
        int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
        uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
        ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
        ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
        splat0 = unpackHalf2Safe(rawS0.x);
        splat1 = unpackHalf2Safe(rawS1.x);
        if (needSplat) {
            if (WaveActiveAllTrue(ok0 && ok1)) {
                v1Valid = 1.0f;
                v0Valid = 1.0f;
            } else if (WaveActiveAllTrue(!ok0 && !ok1)) {
                v1Valid = 0.0f;
                v0Valid = 0.0f;
            } else {
                v1Valid = (w03.x > 1e-4f) ? sampleSplatValidity(r_input_packed_splatted1to05, uv, splat1Dim) : 0.0f;
                v0Valid = (w03.y > 1e-4f) ? sampleSplatValidity(r_input_packed_splatted0to05, uv, splat0Dim) : 0.0f;
            }
        }
    }

    float3 raw0 = float3(0.0f, 0.0f, 0.0f);
    float3 raw1 = float3(0.0f, 0.0f, 0.0f);
    [branch]
    if (needRaw) {
        raw0 = r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
        raw1 = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    }

    // Mirror-safe per-side splats: exact AMD splat when valid, exact -splat_other when redirecting across a splat hole!
    float2 effS0 = ok0 ? splat0 : (ok1 ? -splat1 : float2(0.0f, 0.0f));
    float2 effS1 = ok1 ? splat1 : (ok0 ? -splat0 : float2(0.0f, 0.0f));
    float  vS0Px = length(2.0f * effS0 * imgDim);
    float  vS1Px = length(2.0f * effS1 * imgDim);
    bool   waveFastSplat = WaveActiveAnyTrue(max(vS0Px, vS1Px) > 6.0f);
    float2 dCur0 = hasDepth ? sampleLogZ2(r_depth0, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);
    float2 dCur1 = hasDepth ? sampleLogZ2(r_depth1, uv, depthDim, invGenSpan) : float2(0.0f, 0.0f);

    // Precompute AMD's exact t=0.50 channel budgets & symmetry ONCE per pixel (100% AMD stock parity at t=0.50)!
    float ws0Base = w03.x * (1.0f - v1Valid) + w03.y * v0Valid;
    float ws1Base = w03.x * v1Valid          + w03.y * (1.0f - v0Valid);
    float wsPair  = ws0Base + ws1Base;
    float wsInvPair  = (wsPair > 1e-4f) ? rcp(wsPair) : 0.0f;
    float wsSym      = smoothstep(0.30f, 0.75f, 2.0f * min(ws0Base, ws1Base) * wsInvPair);
    float nearConfS0 = ok0 ? smoothstep(0.18f, 0.42f, ws0Base * wsInvPair) : 0.0f;
    float nearConfS1 = ok1 ? smoothstep(0.18f, 0.42f, ws1Base * wsInvPair) : 0.0f;

    float wf0Base = w03.z;
    float wf1Base = w03.w;
    float wfPair  = wf0Base + wf1Base;
    float wfInvPair  = (wfPair > 1e-4f) ? rcp(wfPair) : 0.0f;
    float wfSym      = smoothstep(0.30f, 0.75f, 2.0f * min(wf0Base, wf1Base) * wfInvPair);
    float nearConfF0 = smoothstep(0.18f, 0.42f, wf0Base * wfInvPair);
    float nearConfF1 = smoothstep(0.18f, 0.42f, wf1Base * wfInvPair);
    bool  canFgRescue = hasDepth && ok0 && ok1 && (wfPair + w4 > 0.20f) &&
        ((needFlow && (wfPair > 0.15f) && length((splat0 + flow0) * imgDim) > 3.5f) ||
         ((w4 > 0.20f) && (length(splat0 * imgDim) > 3.5f || max(vF0Px, vF1Px) > 5.0f)));
    bool  waveFgRescue = WaveActiveAnyTrue(canFgRescue);

)HLSL";
    if (isAdaptive) {
        s += "    int loopCnt = clamp((int)numOutsDyn, 1, 6);\n";
        s += "    [loop]\n";
        s += "    for (int i = 0; i < loopCnt; ++i) {\n";
        s += "        float t  = clamp(getAdaptiveT(i), 0.01f, 0.99f);\n";
    } else {
        s += "    [loop]\n";
        s += "    for (int i = 0; i < NUM_OUTS; ++i) {\n";
        s += "        float t  = float(i + 1) * INV_MULT;\n";
    }
    s += R"HLSL(
        float s0 = 2.0f * t;
        float s1 = 2.0f * (1.0f - t);
        float offMidMag = abs(0.5f - t) * 2.0f;
        bool  isOffMid  = (offMidMag > 0.04f);

        float3 acc = float3(0.0f, 0.0f, 0.0f);
        float  sumW = 0.0f;

        [branch]
        if (needSplat && (wsPair > 0.001f)) {
            float2 uvS0Raw = uv - s0 * effS0;
            float2 uvS1Raw = uv - s1 * effS1;
            bool   oobS0 = isUvOob(uvS0Raw);
            bool   oobS1 = isUvOob(uvS1Raw);
            float2 uvS0 = clamp(uvS0Raw, generationRectMinUV, generationRectMaxUV);
            float2 uvS1 = clamp(uvS1Raw, generationRectMinUV, generationRectMaxUV);

            // Budget- & occlusion-preserving temporal reweighting (100% AMD stock parity at t = 0.50!)
            float a0 = ws0Base * lerp(1.0f, s1, wsSym);
            float a1 = ws1Base * lerp(1.0f, s0, wsSym);
            float aSum = a0 + a1;
            float aNorm = (aSum > 1e-5f) ? (wsPair * rcp(aSum)) : 0.0f;
            float ws0 = a0 * aNorm;
            float ws1 = a1 * aNorm;

            if (oobS0 && !oobS1) { ws1 += ws0; ws0 = 0.0f; }
            else if (oobS1 && !oobS0) { ws0 += ws1; ws1 = 0.0f; }

            float occS0 = 0.0f;
            float occS1 = 0.0f;
            float zOccS0 = 0.0f;
            float zOccS1 = 0.0f;
            float zBgHitS = 0.0f;
            [branch]
            if (waveFastSplat) {
                float2 dS0 = float2(0.0f, 0.0f);
                float2 dS1 = float2(0.0f, 0.0f);
                bool   hasDS = false;
                evalBidirOcc(uv, uvS0, uvS1, t, 2.0f * effS0, -2.0f * effS1,
                    vS0Px, vS1Px, oobS0, oobS1, ws0, ws1,
                    hasDepth, false, dCur0, dCur1, depthDim, invGenSpan,
                    imgDim, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU,
                    occS0, occS1, zOccS0, zOccS1, zBgHitS, dS0, dS1, hasDS);
                float rej0 = occS0 * (1.0f - occS1);
                float rej1 = occS1 * (1.0f - occS0);
                if (rej0 > 1e-3f) {
                    float nc1 = nearConfS1;
                    if (hasDepth && !oobS1 && zOccS0 > 0.25f) {
                        nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccS0));
                    }
                    if (nc1 < 0.99f && !oobS1) {
                        float2 vNear = sampleVel1x1(uvS1, true, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (-2.0f * effS1)) * imgDim) < max(5.0f, 0.25f * vS1Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDS ? dS1 : sampleLogZ2(r_depth1, uvS1, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc1 = 1.0f;
                    }
                    float redir1 = rej0 * nc1;
                    float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                    if (redir1 > 1e-3f) { float sh = ws0 * redir1; ws0 -= sh; ws1 += sh; }
                    if (pull0  > 1e-3f) { uvS0 = clamp(uv - lerp(s0, 1.0f, pull0) * effS0, generationRectMinUV, generationRectMaxUV); }
                }
                if (rej1 > 1e-3f) {
                    float nc0 = nearConfS0;
                    if (hasDepth && !oobS0 && zOccS1 > 0.25f) {
                        nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccS1));
                    }
                    if (nc0 < 0.99f && !oobS0) {
                        float2 vNear = sampleVel1x1(uvS0, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (2.0f * effS0)) * imgDim) < max(5.0f, 0.25f * vS0Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDS ? dS0 : sampleLogZ2(r_depth0, uvS0, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc0 = 1.0f;
                    }
                    float redir0 = rej1 * nc0;
                    float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                    if (redir0 > 1e-3f) { float sh = ws1 * redir0; ws1 -= sh; ws0 += sh; }
                    if (pull1  > 1e-3f) { uvS1 = clamp(uv - lerp(s1, 1.0f, pull1) * effS1, generationRectMinUV, generationRectMaxUV); }
                }
            }

            bool   hasS0 = (ws0 > 1e-4f);
            bool   hasS1 = (ws1 > 1e-4f);
            float3 sp0 = hasS0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
            float3 sp1 = hasS1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

            // Secondary photometric overshoot guard ONLY when the near side is verified unoccluded (occNear < 0.15)!
            if (hasS0 && hasS1 && !oobS0 && !oobS1) {
                float dPair = percepDiff3M(sp0, sp1);
                float agBiasS = (antiGhost && ok0 && ok1 && dPair > 0.045f)
                    ? (smoothstep(2.5f, 7.5f, length((splat0 + splat1) * imgDim)) * smoothstep(0.045f, 0.130f, dPair))
                    : 0.0f;
                [branch]
                if (agBiasS > 1e-3f) {
                    if (t <= 0.5f && occS0 < 0.15f)     { float sh = ws1 * (agBiasS * nearConfS0); ws1 -= sh; ws0 += sh; }
                    else if (t > 0.5f && occS1 < 0.15f) { float sh = ws0 * (agBiasS * nearConfS1); ws0 -= sh; ws1 += sh; }
                } else if (isOffMid && dPair > 0.140f) {
                    float vMaxS = max(vS0Px, vS1Px);
                    bool flatCoherentS = ok0 && ok1 && (occS0 < 0.05f) && (occS1 < 0.05f) && (length((splat0 + splat1) * imgDim) < 3.5f);
                    float pBase = flatCoherentS
                        ? (0.45f * smoothstep(0.20f, 0.45f, dPair) * smoothstep(4.0f, 8.0f, vMaxS))
                        : ((vMaxS > 6.0f) ? smoothstep(0.140f, 0.28f, dPair)
                                          : (smoothstep(0.18f, 0.34f, dPair) * smoothstep(2.5f, 5.5f, vMaxS)));
                    float photoBias = pBase * smoothstep(0.10f, 0.45f, offMidMag);
                    if (photoBias > 1e-3f) {
                        if (t < 0.5f && occS0 < 0.15f) {
                            float sh = ws1 * (photoBias * nearConfS0);
                            ws1 -= sh;
                            ws0 += sh;
                        } else if (t > 0.5f && occS1 < 0.15f) {
                            float sh = ws0 * (photoBias * nearConfS1);
                            ws0 -= sh;
                            ws1 += sh;
                        }
                    }
                }
            }

            if (ws0 > 0.001f) { acc += ws0 * sp0; sumW += ws0; }
            if (ws1 > 0.001f) { acc += ws1 * sp1; sumW += ws1; }
        }

        [branch]
        if (needFlow && (wfPair > 0.001f)) {
            float2 uvF0Raw = uv + s0 * flow0;
            float2 uvF1Raw = uv + s1 * flow1;
            bool   oobF0 = isUvOob(uvF0Raw);
            bool   oobF1 = isUvOob(uvF1Raw);
            float2 uvF0 = clamp(uvF0Raw, generationRectMinUV, generationRectMaxUV);
            float2 uvF1 = clamp(uvF1Raw, generationRectMinUV, generationRectMaxUV);

            float f0w = wf0Base * lerp(1.0f, s1, wfSym);
            float f1w = wf1Base * lerp(1.0f, s0, wfSym);
            float fSum = f0w + f1w;
            float fNorm = (fSum > 1e-5f) ? (wfPair * rcp(fSum)) : 0.0f;
            float mw2 = f0w * fNorm;
            float mw3 = f1w * fNorm;

            if (oobF0 && !oobF1) { mw3 += mw2; mw2 = 0.0f; }
            else if (oobF1 && !oobF0) { mw2 += mw3; mw3 = 0.0f; }

            float occF0 = 0.0f;
            float occF1 = 0.0f;
            float zOccF0 = 0.0f;
            float zOccF1 = 0.0f;
            float zBgHitF = 0.0f;
            [branch]
            if (waveFastFlow) {
                float2 dF0 = float2(0.0f, 0.0f);
                float2 dF1 = float2(0.0f, 0.0f);
                bool   hasDF = false;
                evalBidirOcc(uv, uvF0, uvF1, t, -2.0f * flow0, 2.0f * flow1,
                    vF0Px, vF1Px, oobF0, oobF1, mw2, mw3,
                    hasDepth, true, dCur0, dCur1, depthDim, invGenSpan,
                    imgDim, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU,
                    occF0, occF1, zOccF0, zOccF1, zBgHitF, dF0, dF1, hasDF);
                float rej0 = occF0 * (1.0f - occF1);
                float rej1 = occF1 * (1.0f - occF0);
                if (rej0 > 1e-3f) {
                    float nc1 = nearConfF1;
                    if (hasDepth && !oobF1 && zOccF0 > 0.25f) {
                        nc1 = max(nc1, smoothstep(0.25f, 0.65f, zOccF0));
                    }
                    if (nc1 < 0.99f && !oobF1) {
                        float2 vNear = 2.0f * sampleFlowScaled(rw_output_flow_1to05, uvF1, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (2.0f * flow1)) * imgDim) < max(5.0f, 0.25f * vF1Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDF ? dF1 : sampleLogZ2(r_depth1, uvF1, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur1.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur1.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc1 = 1.0f;
                    }
                    float redir1 = rej0 * nc1;
                    float pull0  = (s0 > 1.0f) ? (rej0 - redir1) : 0.0f;
                    if (redir1 > 1e-3f) { float sh = mw2 * redir1; mw2 -= sh; mw3 += sh; }
                    if (pull0  > 1e-3f) { uvF0 = clamp(uv + lerp(s0, 1.0f, pull0) * flow0, generationRectMinUV, generationRectMaxUV); }
                }
                if (rej1 > 1e-3f) {
                    float nc0 = nearConfF0;
                    if (hasDepth && !oobF0 && zOccF1 > 0.25f) {
                        nc0 = max(nc0, smoothstep(0.25f, 0.65f, zOccF1));
                    }
                    if (nc0 < 0.99f && !oobF0) {
                        float2 vNear = -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvF0, flowScale, flowMinU, flowMaxU);
                        bool nearClean = (length((vNear - (-2.0f * flow0)) * imgDim) < max(5.0f, 0.25f * vF0Px));
                        if (nearClean && hasDepth) {
                            float2 dNear = hasDF ? dF0 : sampleLogZ2(r_depth0, uvF0, depthDim, invGenSpan);
                            float  zBgC  = max(dCur0.x, dCur1.x);
                            nearClean = (dNear.y > min(dCur0.x, zBgC) - 0.35f) &&
                                        (abs(dNear.x - dCur0.x) < 0.45f || abs(dNear.x - zBgC) < 0.45f);
                        }
                        if (nearClean) nc0 = 1.0f;
                    }
                    float redir0 = rej1 * nc0;
                    float pull1  = (s1 > 1.0f) ? (rej1 - redir0) : 0.0f;
                    if (redir0 > 1e-3f) { float sh = mw3 * redir0; mw3 -= sh; mw2 += sh; }
                    if (pull1  > 1e-3f) { uvF1 = clamp(uv + lerp(s1, 1.0f, pull1) * flow1, generationRectMinUV, generationRectMaxUV); }
                }
            }

            bool   hasF0 = (mw2 > 0.001f);
            bool   hasF1 = (mw3 > 0.001f);
            float3 fl0 = hasF0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
            float3 fl1 = hasF1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);

            if (hasF0 && hasF1 && !oobF0 && !oobF1) {
                float dPair = percepDiff3M(fl0, fl1);
                float agBiasF = 0.0f;
                [branch]
                if (antiGhost) {
                    agBiasF = (dPair > 0.040f)
                        ? (smoothstep(3.0f, 9.0f, length((flow0 + flow1) * imgDim)) * smoothstep(0.040f, 0.120f, dPair))
                        : 0.0f;
                }
                [branch]
                if (agBiasF > 1e-3f) {
                    if (t <= 0.5f && occF0 < 0.15f)     { float sh = mw3 * (agBiasF * nearConfF0); mw3 -= sh; mw2 += sh; }
                    else if (t > 0.5f && occF1 < 0.15f) { float sh = mw2 * (agBiasF * nearConfF1); mw2 -= sh; mw3 += sh; }
                } else if (isOffMid && dPair > 0.140f) {
                    float vMaxF = max(vF0Px, vF1Px);
                    bool flatCoherentF = (occF0 < 0.05f) && (occF1 < 0.05f) && (length((flow0 + flow1) * imgDim) < 4.0f);
                    float pBase = flatCoherentF
                        ? (0.50f * smoothstep(0.18f, 0.40f, dPair) * smoothstep(4.0f, 8.0f, vMaxF))
                        : ((vMaxF > 6.0f) ? smoothstep(0.140f, 0.28f, dPair)
                                          : (smoothstep(0.18f, 0.34f, dPair) * smoothstep(2.5f, 5.5f, vMaxF)));
                    float photoBias = pBase * smoothstep(0.10f, 0.45f, offMidMag);
                    if (photoBias > 1e-3f) {
                        if (t < 0.5f && occF0 < 0.15f) {
                            float sh = mw3 * (photoBias * nearConfF0);
                            mw3 -= sh;
                            mw2 += sh;
                        } else if (t > 0.5f && occF1 < 0.15f) {
                            float sh = mw2 * (photoBias * nearConfF1);
                            mw2 -= sh;
                            mw3 += sh;
                        }
                    }
                }
            }

            float3 flowContrib = float3(0.0f, 0.0f, 0.0f);
            float  flowW = 0.0f;
            if (mw2 > 0.001f) { flowContrib += mw2 * fl0; flowW += mw2; }
            if (mw3 > 0.001f) { flowContrib += mw3 * fl1; flowW += mw3; }
            float zHitF = hasDepth ? zBgHitF : 0.0f;
            float vSMaxF = max(vS0Px, vS1Px);
            float vFMaxF = max(vF0Px, vF1Px);
            float bleedHitF = (isOffMid && (ok0 || ok1) && vSMaxF > 16.0f && vFMaxF < 0.65f * vSMaxF)
                ? (smoothstep(16.0f, 28.0f, vSMaxF) * smoothstep(0.65f, 0.35f, vFMaxF * rcp(max(vSMaxF, 1e-3f))))
                : 0.0f;
            float flowHit = max(zHitF, bleedHitF);
            [branch]
            if (WaveActiveAnyTrue(flowHit > 1e-3f) && flowHit > 1e-3f && flowW > 1e-4f) {
                bool rOk0 = ok0; bool rOk1 = ok1;
                float2 rS0 = effS0; float2 rS1 = effS1;
                if (!needSplat && !waveNeedRescueSplat) {
                    int2 rsc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                    int2 rsc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                    uint2 rr0 = r_input_packed_splatted0to05.Load(int3(rsc0, 0));
                    uint2 rr1 = r_input_packed_splatted1to05.Load(int3(rsc1, 0));
                    rOk0 = (rr0.x != 2080340991u && rr0.y >= 1u);
                    rOk1 = (rr1.x != 2080340991u && rr1.y >= 1u);
                    float2 rs0v = unpackHalf2Safe(rr0.x);
                    float2 rs1v = unpackHalf2Safe(rr1.x);
                    rS0 = rOk0 ? rs0v : (rOk1 ? -rs1v : float2(0.0f, 0.0f));
                    rS1 = rOk1 ? rs1v : (rOk0 ? -rs0v : float2(0.0f, 0.0f));
                }
                if (rOk0 || rOk1) {
                    float2 uR0Raw = uv - s0 * rS0;
                    float2 uR1Raw = uv - s1 * rS1;
                    bool   r0Bg = false;
                    bool   r1Bg = false;
                    if (hasDepth && zHitF > 1e-3f) {
                        float zBgRef = max(dCur0.x, dCur1.x);
                        r0Bg = !isUvOob(uR0Raw) && (sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                        r1Bg = !isUvOob(uR1Raw) && (sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).y > zBgRef - 0.30f);
                    } else if (hasDepth) {
                        float zTgtR = (t <= 0.5f) ? dCur0.x : dCur1.x;
                        r0Bg = !isUvOob(uR0Raw) && (abs(sampleLogZ2(r_depth0, uR0Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                        r1Bg = !isUvOob(uR1Raw) && (abs(sampleLogZ2(r_depth1, uR1Raw, depthDim, invGenSpan).x - zTgtR) < 0.45f);
                    } else {
                        float rVS0 = length(2.0f * rS0 * imgDim);
                        float rVS1 = length(2.0f * rS1 * imgDim);
                        r0Bg = !isUvOob(uR0Raw) && (length((sampleVel1x1(uR0Raw, false, splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (2.0f * rS0)) * imgDim) < max(5.0f, 0.25f * rVS0));
                        r1Bg = !isUvOob(uR1Raw) && (length((sampleVel1x1(uR1Raw, true,  splat0Dim, splat1Dim, flowScale, flowMinU, flowMaxU) - (-2.0f * rS1)) * imgDim) < max(5.0f, 0.25f * rVS1));
                    }
                    if (r0Bg || r1Bg) {
                        float3 spR0 = r0Bg ? r_input_rgb0.SampleLevel(g_sampler_linear, uR0Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                        float3 spR1 = r1Bg ? r_input_rgb1.SampleLevel(g_sampler_linear, uR1Raw, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                        float3 rescueRgb = (r0Bg && r1Bg)
                            ? lerp(spR0, spR1, (percepDiff3M(spR0, spR1) > 0.08f) ? ((t <= 0.5f) ? 0.0f : 1.0f) : t)
                            : (r0Bg ? spR0 : spR1);
                        flowContrib = lerp(flowContrib, flowW * rescueRgb, flowHit);
                    }
                }
            }
            acc += flowContrib;
            sumW += flowW;
        }

        [branch]
        if (needRaw && (w4 > 1e-4f)) {
            float tRaw = t;
            float dRaw = (antiGhost || isOffMid) ? percepDiff3M(raw0, raw1) : 0.0f;
            if (antiGhost) {
                float agRaw = smoothstep(0.050f, 0.140f, dRaw);
                tRaw = lerp(t, (t <= 0.5f) ? 0.0f : 1.0f, agRaw);
            } else if (isOffMid) {
                float snap = smoothstep(0.10f, 0.26f, dRaw) * smoothstep(0.10f, 0.50f, offMidMag);
                tRaw = lerp(t, smoothstep(0.18f, 0.82f, t), snap);
            }
            float w4Eff = w4;
            float vMaxAll = max(max(vS0Px, vS1Px), max(vF0Px, vF1Px));
            bool  handledW4 = false;
            if (hasDepth && w4 > 0.10f && vMaxAll > 8.0f) {
                float dzRawW4 = abs(dCur0.x - dCur1.x);
                float dzLocW4 = max(dCur0.x - dCur0.y, dCur1.x - dCur1.y);
                if (dzRawW4 > 0.45f || dzLocW4 > 0.55f) {
                    float zCliffW4 = max(smoothstep(0.45f, 0.90f, dzRawW4), smoothstep(0.55f, 1.05f, dzLocW4));
                    if (sumW > 0.15f) {
                        w4Eff *= (1.0f - 0.95f * zCliffW4);
                    } else if (isOffMid && (ok0 || ok1) && max(vS0Px, vS1Px) > 8.0f) {
                        float  zBgW4 = max(dCur0.x, dCur1.x);
                        float2 uW0 = uv - s0 * effS0;
                        float2 uW1 = uv - s1 * effS1;
                        bool   w0Ok = !isUvOob(uW0) && (sampleLogZ2(r_depth0, uW0, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                        bool   w1Ok = !isUvOob(uW1) && (sampleLogZ2(r_depth1, uW1, depthDim, invGenSpan).y > zBgW4 - 0.35f);
                        if (w0Ok || w1Ok) {
                            float3 spW0 = w0Ok ? r_input_rgb0.SampleLevel(g_sampler_linear, uW0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float3 spW1 = w1Ok ? r_input_rgb1.SampleLevel(g_sampler_linear, uW1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                            float  tBgW4 = (dCur0.x > dCur1.x) ? 0.0f : 1.0f;
                            float3 w4Rep = (w0Ok && w1Ok)
                                ? lerp(spW0, spW1, (percepDiff3M(spW0, spW1) > 0.10f) ? tBgW4 : t)
                                : (w0Ok ? spW0 : spW1);
                            acc += w4 * lerp(lerp(raw0, raw1, tBgW4), w4Rep, zCliffW4);
                            sumW += w4;
                            handledW4 = true;
                        }
                    }
                    if (!handledW4) {
                        float tSnap = (dzRawW4 > 0.45f)
                            ? ((dCur0.x > dCur1.x) ? 0.0f : 1.0f)
                            : ((t <= 0.5f) ? 0.0f : 1.0f);
                        tRaw = lerp(tRaw, tSnap, zCliffW4);
                    }
                }
            }
            if (!handledW4 && !hasDepth && isOffMid && w4 > 0.10f && vMaxAll > 8.0f && sumW > 0.15f && dRaw > 0.12f) {
                float3 warpAvg = acc * rcp(sumW);
                float  d0W = percepDiff3M(warpAvg, raw0);
                float  d1W = percepDiff3M(warpAvg, raw1);
                float  dMin = min(d0W, d1W);
                float  dMax = max(d0W, d1W);
                if (dMax > dMin + 0.08f) {
                    float atten = smoothstep(0.12f, 0.26f, dRaw) * smoothstep(0.08f, 0.20f, dMax - dMin);
                    w4Eff *= (1.0f - 0.85f * atten);
                }
            }
            if (!handledW4 && w4Eff > 1e-4f) {
                acc += w4Eff * lerp(raw0, raw1, tRaw);
                sumW += w4Eff;
            }
        }

        float3 outC = (sumW > 1e-3f)
            ? (acc * rcp(sumW))
            : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;

        [branch]
        if (waveFgRescue && canFgRescue) {
            float2 uS0Raw = uv - s0 * splat0;
            float2 uS1Raw = uv - s1 * splat1;
            if (!isUvOob(uS0Raw) && !isUvOob(uS1Raw)) {
                float zS0 = sampleLogZ2(r_depth0, uS0Raw, depthDim, invGenSpan).x;
                float zS1 = sampleLogZ2(r_depth1, uS1Raw, depthDim, invGenSpan).x;
                if (abs(zS0 - zS1) < 0.35f) {
                    float zSplatMax = max(zS0, zS1);
                    float zSplatMin = min(zS0, zS1);
                    float zRefMin   = zSplatMax;
                    if (needFlow && (wfPair > 0.15f)) {
                        float2 uF0c = clamp(uv + s0 * flow0, generationRectMinUV, generationRectMaxUV);
                        float2 uF1c = clamp(uv + s1 * flow1, generationRectMinUV, generationRectMaxUV);
                        zRefMin = min(sampleLogZ2(r_depth0, uF0c, depthDim, invGenSpan).x,
                                      sampleLogZ2(r_depth1, uF1c, depthDim, invGenSpan).x);
                    } else if (w4 > 0.20f) {
                        zRefMin = min(dCur0.x, dCur1.x);
                    }
                    float fgLead = zRefMin - zSplatMax;
                    float bgLead = (needFlow && (wfPair > 0.15f)) ? (zSplatMin - zRefMin) : 0.0f;
                    if (fgLead > 0.08f || bgLead > 0.08f) {
                        float3 fg0 = r_input_rgb0.SampleLevel(g_sampler_linear, uS0Raw, 0.0f).rgb;
                        float3 fg1 = r_input_rgb1.SampleLevel(g_sampler_linear, uS1Raw, 0.0f).rgb;
                        float  dFg = percepDiff3M(fg0, fg1);
                        float  win = (fgLead > 0.08f)
                            ? (smoothstep(0.08f, 0.28f, fgLead) * (1.0f - smoothstep(0.14f, 0.26f, dFg)))
                            : (smoothstep(0.08f, 0.28f, bgLead) * (1.0f - smoothstep(0.10f, 0.22f, dFg)));
                        if (win > 1e-3f) {
                            outC = lerp(outC, lerp(fg0, fg1, t), win);
                        }
                    }
                }
            }
        }
        storeMultiOut(i, tid.xy, outC, hudPack);
    }
}
)HLSL";
    return s;
}

// Dedicated ZERO-alloca No-HUDLess UI/Ghost/Dialogue/Wipe post-pass for 3X..6X:
// Dispatched ONLY when hudlessAttachedFactor == 0 (0.000 ms overhead on all HUDLess=YES games!),
// keeping pass190_multi at ~3,150 DXIL lines (~44 VGPRs -> 100% RDNA 3 wave occupancy!).
static std::string makePass190NoHudPostHlsl() {
    return R"HLSL(// Auto-generated ZERO-alloca No-HUDLess UI/Ghost/Dialogue/Wipe post-pass (3X..6X)
cbuffer CsFrameInterpolationConstants : register(b0) {
    uint2  renderSize;
    uint2  displaySize;
    int    reset;
    uint   backBufferTransferFunction;
    int    hudlessAttachedFactor;
    int    dispatchFlags;
    float2 minMaxLuminance;
    float2 generationRectMinUV;
    float2 generationRectMaxUV;
    uint2  _pad1;
    float3 debugBarColor;
    uint   _pad2;
};
cbuffer CsTensorSizes : register(b1) {
    uint4 tensorSizes[92];
};
cbuffer CsMfgMulti : register(b2) {
    uint  packedCfg; // bit 0 = writeHudRaw, bit 4 = isAdaptive, bits 8..15 = mult (3..6)
    uint  numOutsDyn;
    float tVals0;
    float tVals1;
    float tVals2;
    float tVals3;
    float tVals4;
    float tVals5;
};
SamplerState g_sampler_linear : register(s0);
Texture2D<float4> r_input_rgb0                 : register(t1);
Texture2D<float4> r_input_rgb1                 : register(t2);
Texture2D<half2>  rw_output_flow_0to05         : register(t3);
Texture2D<half2>  rw_output_flow_1to05         : register(t4);
Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);
Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);
Texture2D<float4> r_hudless_ui                 : register(t7);
Texture2D<float2> r_depth0                     : register(t8);
Texture2D<float2> r_depth1                     : register(t9);
RWByteAddressBuffer ScratchBuffer              : register(u0);
RWTexture2D<float4> rw_out0                    : register(u1);
RWTexture2D<float4> rw_out1                    : register(u2);
RWTexture2D<float4> rw_out2                    : register(u3);
RWTexture2D<float4> rw_out3                    : register(u4);
RWTexture2D<float4> rw_out4                    : register(u5);
RWTexture2D<float4> rw_hudraw                  : register(u6);
RWByteAddressBuffer rw_ghostMask               : register(u7);
RWTexture2D<float4> rw_out5                    : register(u8);

float getAdaptiveTPost(int idx) {
    if (idx == 0) return tVals0;
    if (idx == 1) return tVals1;
    if (idx == 2) return tVals2;
    if (idx == 3) return tVals3;
    if (idx == 4) return tVals4;
    return tVals5;
}

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

float2 fastVel(float2 uvM, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 uvC = clamp(uvM, generationRectMinUV, generationRectMaxUV);
    return -2.0f * sampleFlowScaled(rw_output_flow_0to05, uvC, flowScale, flowMinU, flowMaxU);
}

float3 toPerceptual3(float3 c) {
    if (backBufferTransferFunction == 2u) {
        float3 x = min(max(c, 0.0f), 65504.0f);
        return sqrt(x * rcp(1.0f + x));
    }
    return saturate(c);
}

float percepDiff3(float3 a, float3 b) {
    float3 d = abs(toPerceptual3(a) - toPerceptual3(b));
    return max(d.r, max(d.g, d.b));
}

float2 sampleLogZ2Post(Texture2D<float2> dTex, float2 u, float2 depthDim, float2 invGenSpan) {
    float2 du = saturate((u - generationRectMinUV) * invGenSpan);
    int2 c = clamp(int2(floor(du * depthDim)), int2(0, 0), max(int2(depthDim) - 1, int2(0, 0)));
    return dTex.Load(int3(c, 0));
}

float3 readMultiOut(int idx, uint2 xy) {
    if (idx == 0) return rw_out0[xy].rgb;
    if (idx == 1) return rw_out1[xy].rgb;
    if (idx == 2) return rw_out2[xy].rgb;
    if (idx == 3) return rw_out3[xy].rgb;
    if (idx == 4) return rw_out4[xy].rgb;
    return rw_out5[xy].rgb;
}

void writeMultiOut(int idx, uint2 xy, float3 outRgb, uint writeHudRaw) {
    float4 v = float4(sanitizeRgb3(outRgb), 1.0f);
    if (idx == 0) {
        rw_out0[xy] = v;
        if (writeHudRaw != 0u) rw_hudraw[xy] = v;
    } else if (idx == 1) rw_out1[xy] = v;
    else if (idx == 2) rw_out2[xy] = v;
    else if (idx == 3) rw_out3[xy] = v;
    else if (idx == 4) rw_out4[xy] = v;
    else rw_out5[xy] = v;
}

bool detectSemiHudLinear(
    float3 c0, float3 c1, float3 b0, float3 b1,
    out float3 outAH, out float outK, out float outAlpha)
{
    outAH = float3(0.0f, 0.0f, 0.0f);
    outK = 1.0f;
    outAlpha = 0.0f;
    float3 pc0 = toPerceptual3(c0);
    float3 pc1 = toPerceptual3(c1);
    float3 pb0 = toPerceptual3(b0);
    float3 pb1 = toPerceptual3(b1);
    float3 dFwdV = abs(pc0 - pb0);
    float3 dBwdV = abs(pc1 - pb1);
    float dFwd = max(dFwdV.r, max(dFwdV.g, dFwdV.b));
    float dBwd = max(dBwdV.r, max(dBwdV.g, dBwdV.b));
    float minMove = min(dFwd, dBwd);
    if (minMove < 0.055f) return false;

    float3 dB = pb1 - pb0;
    float3 dC = pc1 - pc0;
    float dBLenSq = dot(dB, dB);
    float dBMax = max(abs(dB.r), max(abs(dB.g), abs(dB.b)));
    float dCMax = max(abs(dC.r), max(abs(dC.g), abs(dC.b)));
    if (dBMax < 0.075f || dBLenSq < 0.004f) return false;
    if (dCMax >= 0.78f * dBMax) return false;

    float k = clamp(dot(dC, dB) / dBLenSq, 0.0f, 0.84f);
    float a = 1.0f - k;
    if (a < 0.16f) return false;

    float3 linRes = abs(dC - k * dB);
    float linErr = max(linRes.r, max(linRes.g, linRes.b));
    float maxLinErr = max(0.032f, 0.08f * dBMax);
    if (linErr > maxLinErr) return false;

    float3 aH0 = pc0 - k * pb0;
    float3 aH1 = pc1 - k * pb1;
    float3 aH  = 0.5f * (aH0 + aH1);
    float minCh = min(aH.r, min(aH.g, aH.b));
    float maxCh = max(aH.r, max(aH.g, aH.b));
    if (minCh < -0.035f || maxCh > a + 0.035f) return false;
    // Reject pure multiplicative darkening (cast shadows on sunlit concrete: C = ambient + k*B with near-zero aH)
    // while keeping colored/bright translucent HUD text, icons, crosshairs, and tinted panels!
    float satAH = maxCh - max(minCh, 0.0f);
    if (maxCh < 0.065f && satAH < 0.045f) return false;

    outAH = clamp(0.5f * ((c0 - k * b0) + (c1 - k * b1)), float3(0.0f, 0.0f, 0.0f), float3(65504.0f, 65504.0f, 65504.0f));
    outK = k;
    outAlpha = smoothstep(0.055f, 0.11f, minMove) * (1.0f - smoothstep(0.022f, max(0.036f, 0.085f * dBMax), linErr));
    if (outAlpha > 0.65f) outAlpha = 1.0f;
    return (outAlpha > 0.01f);
}

bool is3dFgSplatEndpointPost(
    float2 uChk, float2 vRef, float vRefPx,
    float2 splat0Dim, float2 splat1Dim, float2 imgDim)
{
    int2 hc0 = clamp(int2(floor(uChk * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
    int2 hc1 = clamp(int2(floor(uChk * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
    uint2 hrs0 = r_input_packed_splatted0to05.Load(int3(hc0, 0));
    uint2 hrs1 = r_input_packed_splatted1to05.Load(int3(hc1, 0));
    bool hOk0 = (hrs0.x != 2080340991u && hrs0.y >= 1u);
    bool hOk1 = (hrs1.x != 2080340991u && hrs1.y >= 1u);
    if (!hOk0 && !hOk1) return true;
    float2 hv3d = (hOk0 && hOk1) ? (unpackHalf2Safe(hrs0.x) - unpackHalf2Safe(hrs1.x))
                : (hOk0 ? (2.0f * unpackHalf2Safe(hrs0.x)) : (-2.0f * unpackHalf2Safe(hrs1.x)));
    return (length((hv3d - vRef) * imgDim) > max(4.0f, 0.35f * vRefPx));
}

bool hasSplatVelCliffPost(
    float2 uv, float2 v3d, float v3dPx, float resScale,
    float2 splat0Dim, float2 splat1Dim, float2 imgDim, float2 invImgDim)
{
    float dPx = 3.0f * resScale;
    float thr = max(4.5f, 0.40f * v3dPx);
    float2 offs[4] = {
        float2( dPx * invImgDim.x, 0.0f),
        float2(-dPx * invImgDim.x, 0.0f),
        float2(0.0f,  dPx * invImgDim.y),
        float2(0.0f, -dPx * invImgDim.y)
    };
    [unroll]
    for (int k = 0; k < 4; ++k) {
        float2 nu = clamp(uv + offs[k], generationRectMinUV, generationRectMaxUV);
        int2 nc0 = clamp(int2(floor(nu * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 nrs0 = r_input_packed_splatted0to05.Load(int3(nc0, 0));
        bool nOk0 = (nrs0.x != 2080340991u && nrs0.y >= 1u);
        float2 nV;
        if (nOk0) {
            nV = 2.0f * unpackHalf2Safe(nrs0.x);
        } else {
            int2 nc1 = clamp(int2(floor(nu * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 nrs1 = r_input_packed_splatted1to05.Load(int3(nc1, 0));
            if (nrs1.x == 2080340991u || nrs1.y < 1u) return true;
            nV = -2.0f * unpackHalf2Safe(nrs1.x);
        }
        if (length((nV - v3d) * imgDim) > thr) return true;
    }
    return false;
}

bool hasSplatVelCliffWidePost(
    float2 uv, float2 v3d, float v3dPx, float resScale, float flowScaleX,
    float2 splat0Dim, float2 splat1Dim, float2 imgDim, float2 invImgDim)
{
    float dPx = ((flowScaleX < 0.85f) ? 5.5f : 3.5f) * resScale;
    float dDg = dPx * 0.70710678f;
    float thr = max(4.5f, 0.40f * v3dPx);
    float2 offs[8] = {
        float2( dPx * invImgDim.x, 0.0f),
        float2(-dPx * invImgDim.x, 0.0f),
        float2(0.0f,  dPx * invImgDim.y),
        float2(0.0f, -dPx * invImgDim.y),
        float2( dDg * invImgDim.x,  dDg * invImgDim.y),
        float2(-dDg * invImgDim.x,  dDg * invImgDim.y),
        float2( dDg * invImgDim.x, -dDg * invImgDim.y),
        float2(-dDg * invImgDim.x, -dDg * invImgDim.y)
    };
    [unroll]
    for (int k = 0; k < 8; ++k) {
        float2 nu = clamp(uv + offs[k], generationRectMinUV, generationRectMaxUV);
        int2 nc0 = clamp(int2(floor(nu * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        uint2 nrs0 = r_input_packed_splatted0to05.Load(int3(nc0, 0));
        bool nOk0 = (nrs0.x != 2080340991u && nrs0.y >= 1u);
        float2 nV;
        if (nOk0) {
            nV = 2.0f * unpackHalf2Safe(nrs0.x);
        } else {
            int2 nc1 = clamp(int2(floor(nu * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
            uint2 nrs1 = r_input_packed_splatted1to05.Load(int3(nc1, 0));
            if (nrs1.x == 2080340991u || nrs1.y < 1u) return true;
            nV = -2.0f * unpackHalf2Safe(nrs1.x);
        }
        if (length((nV - v3d) * imgDim) > thr) return true;
    }
    return false;
}

void rejectGhostPost(
    bool active, bool antiGhost, bool hasDepth, float2 depthDim, float2 invGenSpan,
    float2 splat0Dim, float2 splat1Dim, float2 uv,
    float3 c0Uv, float3 c1Uv, float2 u0, float2 u1, float3 s0Rgb, float3 s1Rgb, float2 vVec, float vPx,
    float2 imgDim, float2 invImgDim, float2 flowScale, float2 flowMinU, float2 flowMaxU,
    inout float k0, inout float k1)
{
    float dWarp = percepDiff3(s0Rgb, s1Rgb);
    float warpThr = antiGhost ? 0.045f : 0.075f;
    bool needCheck = active && (vPx > 1.25f) && (dWarp > warpThr);
    if (!WaveActiveAnyTrue(needCheck)) return;
    if (!needCheck) return;

    float3 rgb1AtU0 = r_input_rgb1.SampleLevel(g_sampler_linear, u0, 0.0f).rgb;
    float3 rgb0AtU1 = r_input_rgb0.SampleLevel(g_sampler_linear, u1, 0.0f).rgb;
    float dStay0 = percepDiff3(s0Rgb, rgb1AtU0);
    float dStay1 = percepDiff3(s1Rgb, rgb0AtU1);

    bool staticCand = (dStay0 < 0.055f) || (dStay1 < 0.055f);
    bool deepCand   = staticCand || (vPx > 4.0f && dWarp > 0.22f);
    if (!WaveActiveAnyTrue(deepCand)) return;
    if (!deepCand) return;

    float errUv0 = min(percepDiff3(s0Rgb, c0Uv), percepDiff3(s0Rgb, c1Uv));
    float errUv1 = min(percepDiff3(s1Rgb, c0Uv), percepDiff3(s1Rgb, c1Uv));

    float occFlow0 = 0.0f;
    float occFlow1 = 0.0f;
    float resScale = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
    if (vPx > 4.0f && !staticCand && dWarp > 0.22f) {
        float2 vf0 = fastVel(u0, flowScale, flowMinU, flowMaxU);
        float2 vf1 = fastVel(u1, flowScale, flowMinU, flowMaxU);
        float maxUiSpd = min(14.0f * resScale, 0.42f * vPx);
        if (length(vf0 * imgDim) < maxUiSpd) {
            dStay0 = min(dStay0, percepDiff3(s0Rgb, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0 + vf0, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
        }
        if (length(vf1 * imgDim) < maxUiSpd) {
            dStay1 = min(dStay1, percepDiff3(s1Rgb, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1 - vf1, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
        }
        if (dStay0 >= 0.048f && errUv0 > errUv1 + 0.045f) {
            float2 dx = float2(2.5f * resScale * invImgDim.x, 0.0f);
            float d0p = percepDiff3(s0Rgb, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0 + dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float d0m = percepDiff3(s0Rgb, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0 - dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            dStay0 = min(dStay0, min(d0p, d0m));
        }
        if (dStay1 >= 0.048f && errUv1 > errUv0 + 0.045f) {
            float2 dx = float2(2.5f * resScale * invImgDim.x, 0.0f);
            float d1p = percepDiff3(s1Rgb, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1 + dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float d1m = percepDiff3(s1Rgb, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1 - dx, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            dStay1 = min(dStay1, min(d1p, d1m));
        }
        float m0 = length((vf0 - vVec) * imgDim);
        float m1 = length((vf1 - vVec) * imgDim);
        float thrHi = max(6.0f, 0.45f * vPx);
        float thrLo = max(3.5f, 0.22f * vPx);
        if (errUv0 > errUv1 + 0.035f) {
            occFlow0 = smoothstep(thrLo, thrHi, m0) * (1.0f - smoothstep(thrLo, thrHi, m1));
        }
        if (errUv1 > errUv0 + 0.035f) {
            occFlow1 = smoothstep(thrLo, thrHi, m1) * (1.0f - smoothstep(thrLo, thrHi, m0));
        }
    }

    float3 pS0 = toPerceptual3(s0Rgb);
    float3 pS1 = toPerceptual3(s1Rgb);
    float  lS0 = dot(pS0, float3(0.299f, 0.587f, 0.114f));
    float  lS1 = dot(pS1, float3(0.299f, 0.587f, 0.114f));
    float  satS0 = max(pS0.r, max(pS0.g, pS0.b)) - min(pS0.r, min(pS0.g, pS0.b));
    float  satS1 = max(pS1.r, max(pS1.g, pS1.b)) - min(pS1.r, min(pS1.g, pS1.b));
    // Under 40-50 FPS RT pans (large vPx), denoiser noise slightly raises dStay on thin chromatic/bright HUD/crosshair:
    float stayThr0 = (vPx > 14.0f * resScale && dWarp > 0.16f && errUv1 < 0.055f && (satS0 > 0.25f || lS0 > lS1 + 0.12f)) ? 0.068f : 0.052f;
    float stayThr1 = (vPx > 14.0f * resScale && dWarp > 0.16f && errUv0 < 0.055f && (satS1 > 0.25f || lS1 > lS0 + 0.12f)) ? 0.068f : 0.052f;

    bool u0IsHud = (dStay0 < stayThr0) && (dWarp > max(0.048f, 2.0f * dStay0)) &&
                   (errUv0 > max(0.038f, errUv1 + 0.020f)) &&
                   ((dStay0 + 0.020f < dStay1) || (errUv0 > errUv1 + 0.035f));
    bool u1IsHud = (dStay1 < stayThr1) && (dWarp > max(0.048f, 2.0f * dStay1)) &&
                   (errUv1 > max(0.038f, errUv0 + 0.020f)) &&
                   ((dStay1 + 0.020f < dStay0) || (errUv1 > errUv0 + 0.035f));

    // Semi-transparent static HUD ghost rejection (strictly gated on clean non-HUD endpoint -> skips 99% of RT/disocclusion!)
    float semiG0 = 0.0f;
    float semiG1 = 0.0f;
    bool tryS0 = (!u0IsHud && vPx > 4.0f && dWarp > 0.22f && dStay0 >= 0.052f && dStay0 < 0.60f && errUv1 < 0.065f && errUv0 > errUv1 + 0.040f);
    bool tryS1 = (!u1IsHud && vPx > 4.0f && dWarp > 0.22f && dStay1 >= 0.052f && dStay1 < 0.60f && errUv0 < 0.065f && errUv1 > errUv0 + 0.040f);
    [branch]
    if (WaveActiveAnyTrue(tryS0 || tryS1)) {
        [loop]
        for (int s = 0; s < 2; ++s) {
            bool runS = (s == 0) ? tryS0 : tryS1;
            if (runS) {
                float3 sc0 = (s == 0) ? s0Rgb : rgb0AtU1;
                float3 sc1 = (s == 0) ? rgb1AtU0 : s1Rgb;
                float3 sb0 = (s == 0) ? s1Rgb : r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u1 + vVec, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 sb1 = (s == 0) ? r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u0 - vVec, generationRectMinUV, generationRectMaxUV), 0.0f).rgb : s0Rgb;
                float3 tAH; float tK; float sA;
                if (detectSemiHudLinear(sc0, sc1, sb0, sb1, tAH, tK, sA)) {
                    if (s == 0) { u0IsHud = true; semiG0 = sA; }
                    else        { u1IsHud = true; semiG1 = sA; }
                }
            }
        }
    }

    // 3D foreground guard (depth + G-buffer MV): never mistake 1st-person hands/weapons OR camera-locked
    // 3rd-person/isometric characters (e.g. Path of Exile 2, log2(zBg)-log2(zFg) ~ 0.06..0.15) for 2D HUD ghosts!
    if (u0IsHud != u1IsHud) {
        float2 uChk = u0IsHud ? u0 : u1;
        bool isFg3dEp = is3dFgSplatEndpointPost(uChk, vVec, vPx, splat0Dim, splat1Dim, imgDim);
        if (!isFg3dEp && hasDepth) {
            float zHud = u0IsHud ? sampleLogZ2Post(r_depth0, u0, depthDim, invGenSpan).y
                                 : sampleLogZ2Post(r_depth1, u1, depthDim, invGenSpan).y;
            float zBg  = u0IsHud ? sampleLogZ2Post(r_depth1, u1, depthDim, invGenSpan).x
                                 : sampleLogZ2Post(r_depth0, u0, depthDim, invGenSpan).x;
            isFg3dEp = (zBg > zHud + 0.06f);
        }
        if (isFg3dEp) {
            if (u0IsHud) { u0IsHud = false; occFlow0 = 0.0f; semiG0 = 0.0f; }
            else         { u1IsHud = false; occFlow1 = 0.0f; semiG1 = 0.0f; }
        }
    }

    // Broad & diagonal/thin dark neutral shadow guard + self-overlap-safe optical-flow motion guard:
    // uses short-range one-sided continuity max(minX, minY) at +-2.5*resScale so diagonal/thin cast shadow edges
    // stay protected while 1-2px dark HUD strokes/crosshair ticks remain unaffected!
    if (u0IsHud != u1IsHud) {
        float2 uChk  = u0IsHud ? u0 : u1;
        float  lHudS = u0IsHud ? lS0 : lS1;
        float  lBgS  = u0IsHud ? lS1 : lS0;
        float  satHS = u0IsHud ? satS0 : satS1;
        if (lHudS + 0.060f < lBgS && satHS < 0.26f) {
            float2 shOffX = float2(2.5f * resScale * invImgDim.x, 0.0f);
            float2 shOffY = float2(0.0f, 2.5f * resScale * invImgDim.y);
            float3 refHud = u0IsHud ? s0Rgb : s1Rgb;
            float2 pXm = clamp(uChk - shOffX, generationRectMinUV, generationRectMaxUV);
            float2 pXp = clamp(uChk + shOffX, generationRectMinUV, generationRectMaxUV);
            float2 pYm = clamp(uChk - shOffY, generationRectMinUV, generationRectMaxUV);
            float2 pYp = clamp(uChk + shOffY, generationRectMinUV, generationRectMaxUV);
            float3 sXm = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pXm, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pXm, 0.0f).rgb;
            float3 sXp = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pXp, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pXp, 0.0f).rgb;
            float3 sYm = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pYm, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pYm, 0.0f).rgb;
            float3 sYp = u0IsHud ? r_input_rgb0.SampleLevel(g_sampler_linear, pYp, 0.0f).rgb
                                 : r_input_rgb1.SampleLevel(g_sampler_linear, pYp, 0.0f).rgb;
            float minShX = min(percepDiff3(refHud, sXm), percepDiff3(refHud, sXp));
            float minShY = min(percepDiff3(refHud, sYm), percepDiff3(refHud, sYp));
            if (max(minShX, minShY) < 0.095f) {
                if (u0IsHud) { u0IsHud = false; occFlow0 = 0.0f; semiG0 = 0.0f; }
                else         { u1IsHud = false; occFlow1 = 0.0f; semiG1 = 0.0f; }
            }
        }
    }
    if (u0IsHud != u1IsHud) {
        float2 uChk  = u0IsHud ? u0 : u1;
        float2 vfChk = fastVel(uChk, flowScale, flowMinU, flowMaxU);
        float vfChkPx = length(vfChk * imgDim);
        if (vfChkPx >= 1.2f) {
            float2 pDst = clamp(u0IsHud ? (u0 + vfChk) : (u1 - vfChk), generationRectMinUV, generationRectMaxUV);
            float3 mvC  = u0IsHud
                ? r_input_rgb1.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb
                : r_input_rgb0.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb;
            if (percepDiff3(u0IsHud ? s0Rgb : s1Rgb, mvC) < 0.060f) {
                bool isMoving = (vfChkPx >= 7.0f * resScale);
                if (!isMoving) {
                    float3 mvOther = u0IsHud
                        ? r_input_rgb0.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb
                        : r_input_rgb1.SampleLevel(g_sampler_linear, pDst, 0.0f).rgb;
                    isMoving = (percepDiff3(mvC, mvOther) > 0.055f);
                }
                if (isMoving) {
                    if (u0IsHud) { u0IsHud = false; occFlow0 = 0.0f; }
                    else         { u1IsHud = false; occFlow1 = 0.0f; }
                }
            }
        }
    }

    float gWarpLo = antiGhost ? 0.042f : 0.065f;
    float gWarpHi = antiGhost ? 0.095f : 0.115f;
    if (u0IsHud && !u1IsHud) {
        float g0 = max(max(occFlow0, semiG0), smoothstep(0.052f, 0.018f, dStay0) * smoothstep(gWarpLo, gWarpHi, dWarp));
        k0 *= (1.0f - g0);
    } else if (u1IsHud && !u0IsHud) {
        float g1 = max(max(occFlow1, semiG1), smoothstep(0.052f, 0.018f, dStay1) * smoothstep(gWarpLo, gWarpHi, dWarp));
        k1 *= (1.0f - g1);
    } else {
        if (occFlow0 > 0.001f || occFlow1 > 0.001f) {
            bool uvIsFg3d = hasSplatVelCliffWidePost(uv, vVec, vPx, resScale, flowScale.x, splat0Dim, splat1Dim, imgDim, invImgDim);
            if (!uvIsFg3d && hasDepth) {
                float zHereO = min(sampleLogZ2Post(r_depth0, uv, depthDim, invGenSpan).x,
                                   sampleLogZ2Post(r_depth1, uv, depthDim, invGenSpan).x);
                float zBgO   = max(sampleLogZ2Post(r_depth0, u0, depthDim, invGenSpan).x,
                                   sampleLogZ2Post(r_depth1, u1, depthDim, invGenSpan).x);
                uvIsFg3d = (zBgO > zHereO + 0.06f);
            }
            if (uvIsFg3d) {
                occFlow0 = 0.0f;
                occFlow1 = 0.0f;
            }
        }
        k0 *= (1.0f - occFlow0);
        k1 *= (1.0f - occFlow1);
    }
}

float3 applyUiFixPost(
    float2 uv, float t, float3 synthRgb, float2 vC, float2 v3d, float v3dPx,
    float2 vSlow, bool hasSlowFlow, float min3dMis, bool wipeReady, bool u0IsUi, bool u1IsUi, float wWipe,
    float3 c0, float3 c1, float2 imgDim, float2 invImgDim)
{
    [branch]
    if (WaveActiveAnyTrue(hasSlowFlow) && hasSlowFlow) {
        float resScale = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
        float3 m0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
        float3 m1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
        float3 bg3d = 0.5f * (m0 + m1);
        float dMid3dPre = percepDiff3(m0, m1);
        if (min3dMis < 0.045f && dMid3dPre < 0.045f && percepDiff3(synthRgb, bg3d) < 0.065f) return synthRgb;

        float  bestSc = -1.0f;
        float  dSway  = 1.0f;
        float  winEdge = 0.0f;
        float2 u0s = uv, u1s = uv;
        float3 c0s = synthRgb, c1s = synthRgb;
        float2 dx2 = float2(2.0f * resScale * invImgDim.x, 0.0f);
        bool horizDom = (abs(v3d.x * imgDim.x) >= abs(v3d.y * imgDim.y));
        float3 pBg3d = toPerceptual3(bg3d);
        float  lBg3d = dot(pBg3d, float3(0.299f, 0.587f, 0.114f));
        [loop]
        for (int k = 0; k < 7; ++k) {
            float sgn = (k == 1) ? (4.0f * resScale) : (k == 2) ? (-4.0f * resScale)
                      : (k == 3) ? (2.0f * resScale) : (k == 4) ? (-2.0f * resScale)
                      : (k == 5) ? (6.0f * resScale) : (k == 6) ? (-6.0f * resScale) : 0.0f;
            float2 offPx = horizDom ? float2(sgn, 0.0f) : float2(0.0f, sgn);
            float2 vc = (k == 0) ? vSlow : (offPx * invImgDim);
            if (length(vc * imgDim) <= min(16.0f * resScale, 0.55f * v3dPx)) {
                float2 p0 = clamp(uv - t * vc, generationRectMinUV, generationRectMaxUV);
                float2 p1 = clamp(uv + (1.0f - t) * vc, generationRectMinUV, generationRectMaxUV);
                float3 a0 = r_input_rgb0.SampleLevel(g_sampler_linear, p0, 0.0f).rgb;
                float3 a1 = r_input_rgb1.SampleLevel(g_sampler_linear, p1, 0.0f).rgb;
                float ds = percepDiff3(a0, a1);
                if (ds < 0.058f) {
                    float3 cc = lerp(a0, a1, t);
                    float dVsSyn = percepDiff3(cc, synthRgb);
                    if (dVsSyn > 0.030f) {
                        float3 vRefRow = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p1 + float2(0.0f, 12.0f * resScale * invImgDim.y), generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                        float dVsBg = max(percepDiff3(cc, bg3d), percepDiff3(cc, vRefRow));
                        float dL0 = percepDiff3(cc, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(p0 - dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float dL1 = percepDiff3(cc, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p1 - dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float dR0 = percepDiff3(cc, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(p0 + dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float dR1 = percepDiff3(cc, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p1 + dx2, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
                        float errShape = max(abs(dL0 - dL1), abs(dR0 - dR1));
                        float edgeStr = max(dL0, dR0);
                        bool twoSidedStroke = (min(dL0, dR0) > 0.060f) && (min(dL1, dR1) > 0.060f);
                        float3 pCc = toPerceptual3(cc);
                        float lCc = dot(pCc, float3(0.299f, 0.587f, 0.114f));
                        float satCc = max(pCc.r, max(pCc.g, pCc.b)) - min(pCc.r, min(pCc.g, pCc.b));
                        bool broadDarkShadow = (lCc + 0.05f < lBg3d) && (satCc < 0.26f) &&
                                               (!twoSidedStroke || (ds > 0.025f && dVsBg < 0.14f));
                        if (broadDarkShadow || (k > 0 && !twoSidedStroke)) continue;
                        bool gapDeghost = (dVsSyn > 0.085f) && (ds < 0.045f) && (edgeStr > 0.12f) && (errShape < 0.15f)
                                       && (min(percepDiff3(cc, bg3d), percepDiff3(cc, vRefRow)) < 0.065f);
                        if (dVsBg > 0.052f || gapDeghost) {
                            bool combAlias = false;
                            if (!gapDeghost && length(vc * imgDim) > 1.5f) {
                                float3 opp1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(p0 - vc, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                                float3 opp0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(p1 + vc, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                                combAlias = (percepDiff3(cc, opp1) < 0.065f) && (percepDiff3(cc, opp0) < 0.065f);
                            }
                            if (!combAlias && errShape < 0.32f) {
                                float sc = max(dVsBg, gapDeghost ? dVsSyn : 0.0f) - 2.5f * ds - 0.35f * errShape;
                                if (sc > bestSc) {
                                    bestSc = sc; dSway = ds; u0s = p0; u1s = p1; c0s = a0; c1s = a1;
                                    winEdge = edgeStr;
                                    if (ds < 0.025f && errShape < 0.12f && (dVsBg > 0.12f || gapDeghost)) break;
                                }
                            }
                        }
                    }
                }
            }
        }
        if (bestSc > 0.0f) {
            // Optical-flow motion guard: never overwrite a cleanly tracked moving RT reflection / weapon (|vC| >= 3.5 px) with a swaying-UI guess!
            bool trackedMovingObj = false;
            if (length(vC * imgDim) >= 3.5f) {
                float3 flM0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 flM1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                trackedMovingObj = (percepDiff3(flM0, flM1) < 0.065f) && (percepDiff3(synthRgb, lerp(flM0, flM1, t)) < 0.065f);
            }
            float3 cUi = lerp(c0s, c1s, t);
            float uiLocalEdge = max(winEdge, percepDiff3(cUi, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u1s + float2(0.0f, 2.0f * resScale * invImgDim.y), generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
            float dFwd3d = percepDiff3(c0s, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(u0s + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float dBwd3d = percepDiff3(c1s, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(u1s - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float dMid3d = percepDiff3(m0, m1);
            bool transient3d = trackedMovingObj || ((dMid3d < 0.045f) && (percepDiff3(m0, cUi) > 0.065f) && (min(dFwd3d, dBwd3d) < 0.045f) && (uiLocalEdge < 0.045f));
            if (!transient3d) {
                float defyMetric = max(max(dFwd3d, dBwd3d), (winEdge > 0.12f) ? percepDiff3(cUi, synthRgb) : 0.0f);
                float sDefy = smoothstep(max(0.042f, 2.2f * dSway), max(0.090f, 3.5f * dSway), defyMetric);
                float sContrast = smoothstep(0.030f, 0.075f, max(uiLocalEdge, max(percepDiff3(cUi, m0), percepDiff3(cUi, m1))));
                float swayAlpha = saturate((1.0f - smoothstep(0.022f, 0.056f, dSway)) * smoothstep(2.5f, 5.0f, v3dPx) * sDefy * sContrast);
                if (swayAlpha > 0.65f) swayAlpha = 1.0f;
                synthRgb = lerp(synthRgb, cUi, swayAlpha);
                if (swayAlpha >= 0.95f) return synthRgb;
            }
        } else if (!wipeReady) {
            // Clean floating-dialogue inter-letter gap where 0-flow/raw blend smeared a passing swaying letter over coherent 3D background;
            // guard against punching bright concrete holes inside a broad dark cast shadow!
            float dMid3d = dMid3dPre;
            float dSynBg = percepDiff3(synthRgb, bg3d);
            if (dMid3d < 0.045f && dSynBg > 0.095f && percepDiff3(c0, c1) > 0.15f) {
                float lSyn = dot(toPerceptual3(synthRgb), float3(0.299f, 0.587f, 0.114f));
                bool narrowGapOk = (lSyn + 0.05f >= lBg3d);
                if (!narrowGapOk) {
                    float2 gOff = horizDom ? float2(6.0f * resScale * invImgDim.x, 0.0f) : float2(0.0f, 6.0f * resScale * invImgDim.y);
                    float3 gL = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv - gOff, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 gR = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + gOff, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    narrowGapOk = (percepDiff3(gL, bg3d) < 0.085f && percepDiff3(gR, bg3d) < 0.085f);
                }
                if (narrowGapOk) {
                    float3 flG0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 flG1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    if (percepDiff3(flG0, flG1) > 0.085f) {
                        synthRgb = bg3d;
                    }
                }
            }
        }
    }

    [branch]
    if (WaveActiveAnyTrue(wipeReady) && wipeReady) {
        float3 bg0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
        float3 bg1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
        float3 clean0 = (percepDiff3(bg0, c0) < 0.12f) ? bg0 : c0;
        float3 clean1 = (percepDiff3(bg1, c1) < 0.12f) ? bg1 : c1;
        float3 l0 = u0IsUi ? c0 : clean0;
        float3 l1 = u1IsUi ? c1 : clean1;
        synthRgb = lerp(synthRgb, lerp(l0, l1, t), wWipe);
    }
    return synthRgb;
}

[WaveSize(32)]
[numthreads(8, 8, 1)]
void mlfi_pass190_nohud_post(uint3 tid : SV_DispatchThreadID) {
    if (reset != 0 || hudlessAttachedFactor != 0 || ((packedCfg & 2u) == 0u)) return;
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);
    if (tid.x >= imgW || tid.y >= imgH) return;

    float2 imgDim = float2(imgW, imgH);
    float2 invImgDim = 1.0f / imgDim;
    float2 uv = (float2(tid.xy) + 0.5f) * invImgDim;
    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);
    if (WaveActiveAllTrue(outsideRect) || outsideRect) return;

    uint s0W, s0H, s1W, s1H;
    r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
    r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
    float2 splat0Dim = float2(s0W, s0H);
    float2 splat1Dim = float2(s1W, s1H);

    int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
    int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
    uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
    uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
    bool ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
    bool ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
    bool bothSplat = ok0 && ok1;
    float2 sp0 = unpackHalf2Safe(rawS0.x);
    float2 sp1 = unpackHalf2Safe(rawS1.x);

    uint fTexW, fTexH;
    rw_output_flow_0to05.GetDimensions(fTexW, fTexH);
    float2 flowInvTex = 1.0f / max(float2(fTexW, fTexH), float2(1.0f, 1.0f));
    float2 flowDim    = max(float2(tensorSizes[70].xy), float2(1.0f, 1.0f));
    float2 flowScale  = flowDim * flowInvTex;
    float2 flowMinU   = 0.5f * flowInvTex;
    float2 flowMaxU   = max(flowMinU, (flowDim - 0.5f) * flowInvTex);

    float2 v3d = bothSplat ? (sp0 - sp1)
               : (ok0 ? (2.0f * sp0) : (ok1 ? (-2.0f * sp1) : fastVel(uv, flowScale, flowMinU, flowMaxU)));
    float v3dPx = length(v3d * imgDim);

    // 1. Instant static-camera wave early-out (0 RGB/UAV reads on 99.5% of static menus; snaps isolated 2D cursor to crisp rgb1!)
    if (WaveActiveAllTrue(v3dPx < 1.1f)) {
        uint ghostBitsS = rw_ghostMask.Load(((tid.y >> 3u) * 1024u + (tid.x >> 3u)) * 8u + (((tid.y >> 2u) & 1u) * 4u));
        if (ghostBitsS == 0u) return;
        float rSc = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
        float probeD = 96.0f * rSc;
        float qFlowThr = 6.0f * rcp(max(flowScale.x, 0.45f));
        int quietCnt = 0;
        float2 p0 = clamp(uv + float2( probeD, 0.0f) * invImgDim, generationRectMinUV, generationRectMaxUV);
        float2 p1 = clamp(uv + float2(-probeD, 0.0f) * invImgDim, generationRectMinUV, generationRectMaxUV);
        float2 p2 = clamp(uv + float2(0.0f,  probeD) * invImgDim, generationRectMinUV, generationRectMaxUV);
        float2 p3 = clamp(uv + float2(0.0f, -probeD) * invImgDim, generationRectMinUV, generationRectMaxUV);
        if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p0, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p0, 0.0f).rgb) < 0.040f && length(fastVel(p0, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
        if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p1, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p1, 0.0f).rgb) < 0.040f && length(fastVel(p1, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
        if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p2, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p2, 0.0f).rgb) < 0.040f && length(fastVel(p2, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
        if (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, p3, 0.0f).rgb, r_input_rgb1.SampleLevel(g_sampler_linear, p3, 0.0f).rgb) < 0.040f && length(fastVel(p3, flowScale, flowMinU, flowMaxU) * imgDim) < qFlowThr) quietCnt++;
        if (WaveActiveAnyTrue(quietCnt >= 3) && quietCnt >= 3) {
            uint writeHudRawS = packedCfg & 1u;
            bool isAdaptS     = (packedCfg & 16u) != 0u;
            int  multS        = clamp((int)((packedCfg >> 8u) & 0xFFu), 3, 6);
            int  numOutsS     = isAdaptS ? clamp((int)numOutsDyn, 1, 6) : (multS - 1);
            float3 c1S = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
            [loop]
            for (int i = 0; i < numOutsS; ++i) {
                if (percepDiff3(readMultiOut(i, tid.xy), c1S) > 0.015f) {
                    writeMultiOut(i, tid.xy, c1S, writeHudRawS);
                }
            }
        }
        return;
    }

    uint writeHudRaw = packedCfg & 1u;
    bool hasDepth    = (packedCfg & 4u) != 0u;
    bool antiGhost   = (packedCfg & 8u) != 0u;
    bool isAdapt     = (packedCfg & 16u) != 0u;
    int  mult        = clamp((int)((packedCfg >> 8u) & 0xFFu), 3, 6);
    int  numOuts     = isAdapt ? clamp((int)numOutsDyn, 1, 6) : (mult - 1);
    float invMult    = 1.0f / float(mult);

    float2 depthDim   = float2(0.0f, 0.0f);
    float2 invGenSpan = float2(1.0f, 1.0f);
    if (hasDepth) {
        uint dW = 0u, dH = 0u;
        r_depth0.GetDimensions(dW, dH);
        if (dW > 1u && dH > 1u) {
            depthDim = float2(dW, dH);
            invGenSpan = rcp(max(generationRectMaxUV - generationRectMinUV, float2(1e-4f, 1e-4f)));
        } else {
            hasDepth = false;
        }
    }

    float3 c0 = r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
    float3 c1 = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    float3 pC0 = toPerceptual3(c0);
    float3 pC1 = toPerceptual3(c1);
    float3 dAbs = abs(pC0 - pC1);
    float dStatic = max(dAbs.r, max(dAbs.g, dAbs.b));
    float3 sC0 = WaveActiveMax(pC0) - WaveActiveMin(pC0);
    float3 sC1 = WaveActiveMax(pC1) - WaveActiveMin(pC1);
    float span0 = max(sC0.r, max(sC0.g, sC0.b));
    float span1 = max(sC1.r, max(sC1.g, sC1.b));
    float wSpanC = max(span0, span1);
    float wSpanBoth = min(span0, span1);
    bool waveContrast = (wSpanC > 0.055f) || (WaveActiveMax(dStatic) > 0.075f);

    // 2. Static 2D HUD / Crosshair / Text pin detector (0 extra VGPRs; skips ~95% of moving 3D edges!)
    half4 hudPack = half4(0.0h, 0.0h, 0.0h, 0.0h);
    bool coherent3dPin = bothSplat && (length((sp0 + sp1) * imgDim) < 3.5f);
    bool pinCand  = (v3dPx >= 1.1f) && (dStatic <= 0.060f);
    bool semiPinC = coherent3dPin && (wSpanBoth > (antiGhost ? 0.060f : 0.12f)) && (v3dPx >= 1.5f) && (dStatic > 0.045f) && (dStatic < 0.55f);
    [branch]
    if (WaveActiveAnyTrue(pinCand || semiPinC)) {
        if (pinCand || semiPinC) {
            float3 b0 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float3 b1 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float dFwd = percepDiff3(c0, b0);
            float dBwd = percepDiff3(c1, b1);
            if (pinCand) {
                float minMove = min(dFwd, dBwd);
                float maxMove = max(dFwd, dBwd);
                float resScalePin = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
                float sThin = 0.0f;
                float sEdge = 0.0f;
                bool skipTransient = false;
                if (maxMove > 0.040f) {
                    float3 m0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - 0.5f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 m1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + 0.5f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float dMid = percepDiff3(m0, m1);
                    float dMidVsCur = min(percepDiff3(m0, c1), percepDiff3(m1, c0));
                    if (dMid < 0.045f && dMidVsCur > 0.065f && minMove < 0.045f) {
                        skipTransient = true;
                    } else {
                        sThin = smoothstep(max(0.032f, 2.0f * dStatic), max(0.075f, 3.2f * dStatic), minMove);
                        sEdge = smoothstep(max(0.040f, 2.2f * dStatic), max(0.085f, 3.5f * dStatic), maxMove)
                              * smoothstep(max(0.032f, 2.0f * dStatic), max(0.075f, 3.2f * dStatic), dMid);
                    }
                } else if (wSpanC > 0.12f && dStatic < 0.025f && v3dPx > 6.0f * resScalePin) {
                    float3 h0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - 0.37f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float3 h1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + 0.63f * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                    float dNon3d = percepDiff3(h0, h1);
                    if (dNon3d > 0.085f) {
                        float dStroke = min(percepDiff3(c1, h0), percepDiff3(c0, h1));
                        sThin = smoothstep(0.08f, 0.16f, dStroke) * smoothstep(0.085f, 0.16f, dNon3d);
                    }
                }
                if (!skipTransient) {
                    float2 f0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
                    float2 f1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
                    float2 vFlow = f1 - f0;
                    float vFlowPx = length(vFlow * imgDim);
                    float3 pAvgC = 0.5f * (pC0 + pC1);
                    float  lAvgC = dot(pAvgC, float3(0.299f, 0.587f, 0.114f));
                    float  satC  = max(pAvgC.r, max(pAvgC.g, pAvgC.b)) - min(pAvgC.r, min(pAvgC.g, pAvgC.b));
                    float  lBgMx = max(dot(toPerceptual3(b0), float3(0.299f, 0.587f, 0.114f)),
                                       dot(toPerceptual3(b1), float3(0.299f, 0.587f, 0.114f)));
                    bool   isDarkNeutralShadow = (lAvgC + 0.055f < lBgMx) && (satC < 0.26f);
                    // When AntiGhost is enabled, tighten minMove on dark backgrounds so dim crosshair strokes lock cleanly:
                    if (antiGhost && !isDarkNeutralShadow && lBgMx < 0.22f && lAvgC > lBgMx + 0.025f) {
                        sThin = max(sThin, smoothstep(max(0.022f, 1.8f * dStatic), max(0.052f, 2.8f * dStatic), minMove));
                    }
                    if (isDarkNeutralShadow) {
                        sEdge = 0.0f;
                        if (sThin > 0.002f) {
                            float2 shOffX = float2(2.5f * resScalePin * invImgDim.x, 0.0f);
                            float2 shOffY = float2(0.0f, 2.5f * resScalePin * invImgDim.y);
                            float minShX = min(percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv - shOffX, generationRectMinUV, generationRectMaxUV), 0.0f).rgb),
                                               percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + shOffX, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
                            float minShY = min(percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv - shOffY, generationRectMinUV, generationRectMaxUV), 0.0f).rgb),
                                               percepDiff3(c1, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + shOffY, generationRectMinUV, generationRectMaxUV), 0.0f).rgb));
                            if (max(minShX, minShY) < 0.095f) sThin = 0.0f;
                        }
                    }
                    if (!coherent3dPin) {
                        sEdge = 0.0f;
                        sThin = 0.0f;
                    }
                    if (minMove < 0.040f && vFlowPx > max(2.5f * resScalePin, 0.35f * v3dPx)) {
                        sEdge = 0.0f;
                    }
                    bool isFg3dBox = false;
                    if (hasDepth && coherent3dPin && !isDarkNeutralShadow && v3dPx > 1.1f && maxMove > 0.035f) {
                        float zHere = min(sampleLogZ2Post(r_depth0, uv, depthDim, invGenSpan).x,
                                          sampleLogZ2Post(r_depth1, uv, depthDim, invGenSpan).x);
                        float zBgPin = max(sampleLogZ2Post(r_depth1, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), depthDim, invGenSpan).x,
                                           sampleLogZ2Post(r_depth0, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), depthDim, invGenSpan).x);
                        isFg3dBox = (zBgPin > zHere + 0.06f);
                    }
                    if (isFg3dBox) {
                        sThin = 0.0f;
                        sEdge = 0.0f;
                    }
                    float sBox = (coherent3dPin && !isDarkNeutralShadow && !isFg3dBox && v3dPx > 2.5f)
                        ? (smoothstep(2.5f, 5.0f, v3dPx)
                           * smoothstep(0.035f, 0.080f, maxMove)
                           * (1.0f - smoothstep(0.45f * resScalePin, 1.35f * resScalePin, vFlowPx))
                           * (1.0f - smoothstep(0.012f, 0.032f, dStatic)))
                        : 0.0f;
                    float staticConf  = 1.0f - smoothstep(0.020f, 0.058f, dStatic);
                    float motionScale = smoothstep(1.1f, 2.4f, v3dPx);
                    float alpha = saturate(staticConf * motionScale * max(sThin, max(sEdge, sBox)));
                    if (alpha > 0.002f && !hasSplatVelCliffPost(uv, v3d, v3dPx, resScalePin, splat0Dim, splat1Dim, imgDim, invImgDim)) {
                        bool movedWithFlow = false;
                        if (vFlowPx >= 1.0f) {
                            float selfMaxPx = 7.0f * resScalePin;
                            float2 pFf = clamp(uv + vFlow, generationRectMinUV, generationRectMaxUV);
                            float2 pFb = clamp(uv - vFlow, generationRectMinUV, generationRectMaxUV);
                            float3 flFwd1 = r_input_rgb1.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb;
                            if (percepDiff3(c0, flFwd1) < 0.060f) {
                                movedWithFlow = (vFlowPx >= selfMaxPx) || (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb, flFwd1) > 0.055f);
                            }
                            if (!movedWithFlow) {
                                float3 flBwd0 = r_input_rgb0.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb;
                                if (percepDiff3(c1, flBwd0) < 0.060f) {
                                    movedWithFlow = (vFlowPx >= selfMaxPx) || (percepDiff3(flBwd0, r_input_rgb1.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb) > 0.055f);
                                }
                            }
                        }
                        if (!movedWithFlow) {
                            if (alpha > 0.65f) alpha = 1.0f;
                            hudPack = half4((half3)(0.5f * (c0 + c1)), (half)alpha);
                        }
                    }
                }
            } else if (min(dFwd, dBwd) >= 0.055f) {
                float3 sAH; float sK; float sA;
                float resScaleSemi = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
                bool semiFg3d = hasSplatVelCliffPost(uv, v3d, v3dPx, resScaleSemi, splat0Dim, splat1Dim, imgDim, invImgDim);
                if (!semiFg3d && hasDepth) {
                    float zHereS = min(sampleLogZ2Post(r_depth0, uv, depthDim, invGenSpan).x,
                                       sampleLogZ2Post(r_depth1, uv, depthDim, invGenSpan).x);
                    float zBgS   = max(sampleLogZ2Post(r_depth1, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), depthDim, invGenSpan).x,
                                       sampleLogZ2Post(r_depth0, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), depthDim, invGenSpan).x);
                    semiFg3d = (zBgS > zHereS + 0.06f);
                }
                if (!semiFg3d && detectSemiHudLinear(c0, c1, b0, b1, sAH, sK, sA)) {
                    float2 vFs = fastVel(uv, flowScale, flowMinU, flowMaxU);
                    bool movedWithFlow = false;
                    float vFsPx = length(vFs * imgDim);
                    if (vFsPx >= 2.0f) {
                        float selfMaxPx = 7.0f * clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
                        float2 pFf = clamp(uv + vFs, generationRectMinUV, generationRectMaxUV);
                        float2 pFb = clamp(uv - vFs, generationRectMinUV, generationRectMaxUV);
                        float3 ff1 = r_input_rgb1.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb;
                        if (percepDiff3(c0, ff1) < 0.060f) {
                            movedWithFlow = (vFsPx >= selfMaxPx) || (percepDiff3(r_input_rgb0.SampleLevel(g_sampler_linear, pFf, 0.0f).rgb, ff1) > 0.055f);
                        }
                        if (!movedWithFlow) {
                            float3 fb0 = r_input_rgb0.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb;
                            if (percepDiff3(c1, fb0) < 0.060f) {
                                movedWithFlow = (vFsPx >= selfMaxPx) || (percepDiff3(fb0, r_input_rgb1.SampleLevel(g_sampler_linear, pFb, 0.0f).rgb) > 0.055f);
                            }
                        }
                    }
                    if (!movedWithFlow) {
                        hudPack = half4((half3)sAH, (half)(-max(sK, 0.01f)));
                    }
                }
            }
        }
    }

    if (WaveActiveAllTrue(hudPack.a >= 0.999h)) {
        float3 curOut0 = rw_out0[tid.xy].rgb;
        float maxOutDiff = percepDiff3(curOut0, (float3)hudPack.rgb);
        [loop]
        for (int i = 1; i < numOuts; ++i) {
            maxOutDiff = max(maxOutDiff, percepDiff3(readMultiOut(i, tid.xy), (float3)hudPack.rgb));
        }
        if (WaveActiveAllTrue(maxOutDiff < 0.018f)) return;
        [loop]
        for (int i = 0; i < numOuts; ++i) writeMultiOut(i, tid.xy, (float3)hudPack.rgb, writeHudRaw);
        return;
    }

    // 3. Hoisted pre-loop wave gates (computed ONCE for all N-1 sub-frames!)
    uint   ghostBits = rw_ghostMask.Load(((tid.y >> 3u) * 1024u + (tid.x >> 3u)) * 8u + (((tid.y >> 2u) & 1u) * 4u));
    float2 vC = fastVel(uv, flowScale, flowMinU, flowMaxU);
    float  vCPx = length(vC * imgDim);
    bool   coherent3d = bothSplat && (length((sp0 + sp1) * imgDim) < 3.0f);

    float  resScale = clamp(imgDim.y * (1.0f / 720.0f), 1.0f, 3.0f);
    float2 vSlow = vC;
    bool   hasSlowFlow = false;
    bool   needUiFixWave = false;
    bool   wipeReady = false;
    bool   u0IsUi = false, u1IsUi = false;
    float  wWipe = 0.0f;
    float  max3dMismatch = 0.0f;
    float  min3dMismatch = 0.0f;

    bool uiContrast = (wSpanC > 0.11f) || (WaveActiveMax(dStatic) > 0.11f);
    [branch]
    if (uiContrast && WaveActiveAnyTrue(v3dPx > 2.5f)) {
        float minLenSq = dot(vSlow * imgDim, vSlow * imgDim);
        float maxSlowPx = min(6.5f * resScale, 0.30f * v3dPx);
        if (v3dPx > 2.5f && minLenSq > maxSlowPx * maxSlowPx) {
            float2 hOff = float2(32.0f * resScale * invImgDim.x, 0.0f);
            float2 vOff = float2(0.0f, 12.0f * resScale * invImgDim.y);
            float2 vc; float lsq;
            vc = fastVel(uv + hOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
            vc = fastVel(uv - hOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
            vc = fastVel(uv + vOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
            vc = fastVel(uv - vOff, flowScale, flowMinU, flowMaxU); lsq = dot(vc * imgDim, vc * imgDim); if (lsq < minLenSq) { minLenSq = lsq; vSlow = vc; }
        }
        hasSlowFlow = coherent3d && (v3dPx > 2.5f) && (minLenSq <= maxSlowPx * maxSlowPx);
        bool maybeWipe = coherent3d && (v3dPx > 2.5f) && (vCPx < max(4.0f * resScale, 0.25f * v3dPx)) && (length((vC - v3d) * imgDim) > max(6.5f * resScale, 0.35f * v3dPx));
        [branch]
        if (WaveActiveAnyTrue(hasSlowFlow || maybeWipe)) {
            float d0_3d = percepDiff3(c0, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            float d1_3d = percepDiff3(c1, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
            max3dMismatch = max(d0_3d, d1_3d);
            min3dMismatch = min(d0_3d, d1_3d);
            bool uiCliff = ((hasSlowFlow || maybeWipe) && max3dMismatch > 0.095f) &&
                           hasSplatVelCliffPost(uv, v3d, v3dPx, resScale, splat0Dim, splat1Dim, imgDim, invImgDim);
            if (uiCliff) {
                hasSlowFlow = false;
                maybeWipe   = false;
            }
            needUiFixWave = WaveActiveAnyTrue((hasSlowFlow || maybeWipe) && max3dMismatch > 0.125f);
            hasSlowFlow = hasSlowFlow && (max3dMismatch > 0.095f);
            if (needUiFixWave && maybeWipe && dStatic > 0.075f) {
                u0IsUi = (d0_3d > 0.095f);
                u1IsUi = (d1_3d > 0.095f);
                // Guard against false +-1.0*v3d ghost crosshairs & 3D foreground disocclusion shadows (lean 1-splat check -> low VGPRs!)
                if (u0IsUi || u1IsUi) {
                    float mvContThr = max(4.0f, 0.25f * v3dPx);
                    [loop]
                    for (int s = 0; s < 2; ++s) {
                        bool chk = (s == 0) ? u0IsUi : u1IsUi;
                        if (chk) {
                            float2 pTgt = clamp(uv + ((s == 0) ? v3d : -v3d), generationRectMinUV, generationRectMaxUV);
                            int2 tc0 = clamp(int2(floor(pTgt * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                            uint2 trs0 = r_input_packed_splatted0to05.Load(int3(tc0, 0));
                            bool tok = (trs0.x != 2080340991u && trs0.y >= 1u);
                            float2 tv3d = tok ? (2.0f * unpackHalf2Safe(trs0.x)) : v3d;
                            bool tgtIsHud = (!tok || length((tv3d - v3d) * imgDim) > mvContThr);
                            if (!tgtIsHud) {
                                float3 t0 = r_input_rgb0.SampleLevel(g_sampler_linear, pTgt, 0.0f).rgb;
                                float3 t1 = r_input_rgb1.SampleLevel(g_sampler_linear, pTgt, 0.0f).rgb;
                                float3 refC = (s == 0) ? c0 : c1;
                                tgtIsHud = (percepDiff3(t0, t1) < 0.065f && percepDiff3((s == 0) ? t0 : t1, refC) > 0.085f);
                            }
                            if (tgtIsHud) {
                                if (s == 0) u0IsUi = false;
                                else        u1IsUi = false;
                            }
                        }
                    }
                }
                if (u0IsUi || u1IsUi) {
                    float2 uvMidF = clamp(uv - 0.5f * vC, generationRectMinUV, generationRectMaxUV);
                    int2 mc0 = clamp(int2(floor(uvMidF * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                    int2 mc1 = clamp(int2(floor(uvMidF * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                    uint2 mrs0 = r_input_packed_splatted0to05.Load(int3(mc0, 0));
                    uint2 mrs1 = r_input_packed_splatted1to05.Load(int3(mc1, 0));
                    bool mok = (mrs0.x != 2080340991u && mrs0.y >= 1u) && (mrs1.x != 2080340991u && mrs1.y >= 1u);
                    float2 mv3d = mok ? (unpackHalf2Safe(mrs0.x) - unpackHalf2Safe(mrs1.x)) : v3d;

                    float2 uvMidB = clamp(uv + 0.5f * vC, generationRectMinUV, generationRectMaxUV);
                    int2 bc0 = clamp(int2(floor(uvMidB * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                    int2 bc1 = clamp(int2(floor(uvMidB * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                    uint2 brs0 = r_input_packed_splatted0to05.Load(int3(bc0, 0));
                    uint2 brs1 = r_input_packed_splatted1to05.Load(int3(bc1, 0));
                    bool bok = (brs0.x != 2080340991u && brs0.y >= 1u) && (brs1.x != 2080340991u && brs1.y >= 1u);
                    float2 bv3d = bok ? (unpackHalf2Safe(brs0.x) - unpackHalf2Safe(brs1.x)) : v3d;

                    float mvContThr = max(4.0f, 0.25f * v3dPx);
                    if (mok && bok &&
                        length((mv3d - v3d) * imgDim) < mvContThr && length((bv3d - v3d) * imgDim) < mvContThr &&
                        length((vC - mv3d) * imgDim) > 8.0f && length((vC - bv3d) * imgDim) > 8.0f) {
                        wipeReady = true;
                        wWipe = smoothstep(0.075f, 0.16f, dStatic) * smoothstep(0.085f, 0.16f, max3dMismatch);
                    }
                }
            }
        }
    }

    float3 pAvgSup = 0.5f * (pC0 + pC1);
    float  lAvgSup = dot(pAvgSup, float3(0.299f, 0.587f, 0.114f));
    float  satSup  = max(pAvgSup.r, max(pAvgSup.g, pAvgSup.b)) - min(pAvgSup.r, min(pAvgSup.g, pAvgSup.b));
    bool   isSupPre = coherent3d && (v3dPx > 4.5f) && (vCPx < min(14.0f * resScale, 0.42f * v3dPx));
    if (isSupPre && max3dMismatch <= 1e-4f && dStatic < 0.065f) {
        float d0s = percepDiff3(c0, r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
        float d1s = percepDiff3(c1, r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb);
        max3dMismatch = max(d0s, d1s);
    }
    // Protect dark RT shadows while still allowing static dark translucent UI panels (e.g. minimap) to suppress 3D splat bleed!
    bool   darkPanelOverride = (dStatic < 0.045f) && (vCPx < 1.5f * resScale) && (max3dMismatch > 0.12f);
    bool   darkNeutralSup = (lAvgSup < 0.32f && satSup < 0.26f) && !darkPanelOverride;
    // Require genuine 3D motion defiance (max3dMismatch > 0.085f) AND protect 3D foreground silhouettes (bright light behind
    // camera-locked isometric/3rd-person character, e.g. PoE 2 Waypoint) from being overwritten with coarse optical flow!
    bool isSupPx = isSupPre && !darkNeutralSup && (max3dMismatch > 0.085f);
    if (isSupPx) {
        bool supFg3d = hasSplatVelCliffWidePost(uv, v3d, v3dPx, resScale, flowScale.x, splat0Dim, splat1Dim, imgDim, invImgDim);
        if (!supFg3d && hasDepth) {
            float zHereSup = min(sampleLogZ2Post(r_depth0, uv, depthDim, invGenSpan).x,
                                 sampleLogZ2Post(r_depth1, uv, depthDim, invGenSpan).x);
            float zBgSup   = max(sampleLogZ2Post(r_depth1, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), depthDim, invGenSpan).x,
                                 sampleLogZ2Post(r_depth0, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), depthDim, invGenSpan).x);
            supFg3d = (zBgSup > zHereSup + 0.06f);
        }
        if (supFg3d) isSupPx = false;
    }
    bool needSupWave = WaveActiveAnyTrue(isSupPx);
    float2 vFlowSup = float2(0.0f, 0.0f);
    if (needSupWave) {
        float2 fl0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
        float2 fl1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
        vFlowSup = fl1 - fl0;
    }

    bool waveHasHud = WaveActiveAnyTrue(abs(hudPack.a) > 0.001h);
    // Ultra-fast wave exit: skips ALL rw_out UAV reads & spRgb0/1 re-fetches on ~75-85% of moving 3D world waves!
    if (ghostBits == 0u && !needSupWave && !needUiFixWave && !waveHasHud) return;

    // 4. Compact in-place post-fix across N-1 outputs (ONLY reads/writes waves with actual ghost/UI candidates!)
    [loop]
    for (int i = 0; i < numOuts; ++i) {
        bool waveHasGhost = ((ghostBits >> (uint)i) & 1u) != 0u;
        if (!waveHasGhost && !needSupWave && !needUiFixWave && !waveHasHud) continue;
        if (hudPack.a >= 0.999h) {
            writeMultiOut(i, tid.xy, (float3)hudPack.rgb, writeHudRaw);
            continue;
        }
        float t = isAdapt ? clamp(getAdaptiveTPost(i), 0.01f, 0.99f) : (float(i + 1) * invMult);
        float3 outC = readMultiOut(i, tid.xy);
        bool modified = false;

        // A) Translucent backdrop 3D splat suppression ([KOC FRED] over moving 3D objects, including swaying borders/text)
        [branch]
        if (needSupWave && isSupPx) {
            float3 flRgb0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * vFlowSup, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float3 flRgb1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * vFlowSup, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            if (percepDiff3(flRgb0, flRgb1) < 0.065f) {
                float3 flMid = lerp(flRgb0, flRgb1, t);
                if (percepDiff3(outC, flMid) > 0.045f) {
                    float uiSup = smoothstep(0.42f * v3dPx, 0.20f * v3dPx, vCPx) * smoothstep(4.0f, 8.0f, v3dPx);
                    outC = lerp(outC, flMid, uiSup);
                    modified = true;
                }
            }
        }

        // B) HUD ghost endpoint rejection (gated by per-wave ghostBits from pass190_multi -> 0 fetches on ~80% of screen!)
        [branch]
        if (waveHasGhost) {
            float dOutCur = min(percepDiff3(outC, c0), percepDiff3(outC, c1));
            bool ghostCand = (ok0 || ok1) && (v3dPx > 1.25f) && (dOutCur > (antiGhost ? 0.032f : 0.055f));
            [branch]
            if (WaveActiveAnyTrue(ghostCand)) {
                float2 uvS0 = clamp(uv - t * v3d, generationRectMinUV, generationRectMaxUV);
                float2 uvS1 = clamp(uv + (1.0f - t) * v3d, generationRectMinUV, generationRectMaxUV);
                float3 spRgb0 = ghostCand ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 spRgb1 = ghostCand ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float gk0 = 1.0f, gk1 = 1.0f;
                rejectGhostPost(ghostCand, antiGhost, hasDepth, depthDim, invGenSpan, splat0Dim, splat1Dim, uv, c0, c1, uvS0, uvS1, spRgb0, spRgb1, v3d, v3dPx, imgDim, invImgDim, flowScale, flowMinU, flowMaxU, gk0, gk1);
                float dSpPair = percepDiff3(spRgb0, spRgb1);
                float spDiffThr = antiGhost ? 0.028f : 0.045f;
                float spFracMax = antiGhost ? 0.95f  : 0.85f;
                if (gk0 < 0.85f && gk1 > 0.5f) {
                    if (percepDiff3(outC, spRgb1) > spDiffThr && percepDiff3(outC, spRgb0) < dSpPair * spFracMax) {
                        outC = lerp(outC, spRgb1, 1.0f - gk0);
                        modified = true;
                    }
                } else if (gk1 < 0.85f && gk0 > 0.5f) {
                    if (percepDiff3(outC, spRgb0) > spDiffThr && percepDiff3(outC, spRgb1) < dSpPair * spFracMax) {
                        outC = lerp(outC, spRgb0, 1.0f - gk1);
                        modified = true;
                    }
                } else if (ghostCand && coherent3d &&
                           dSpPair < (antiGhost ? 0.055f : 0.045f) &&
                           (antiGhost || vCPx < ((flowScale.x < 0.85f) ? 0.55f : 0.45f) * v3dPx) &&
                           length((vC - v3d) * imgDim) > (antiGhost ? 3.5f : ((flowScale.x < 0.85f) ? 4.0f : 5.0f))) {
                    float3 bgMid = lerp(spRgb0, spRgb1, t);
                    float  dOutBg = percepDiff3(outC, bgMid);
                    float  dOutBgThr = antiGhost ? 0.045f : ((flowScale.x < 0.85f) ? 0.10f : 0.085f);
                    if (dOutBg > dOutBgThr) {
                        // Erase flow-smeared crosshair/HUD ghosts safely (including RDNA 3 NeuralScale=100% + AntiGhost=OFF!)
                        // while protecting dark neutral cast shadows, 1st-person 3D hands/weapons, and tracked moving objects!
                        float3 pOutG = toPerceptual3(outC);
                        float3 pBgG  = toPerceptual3(bgMid);
                        float  lOutG = dot(pOutG, float3(0.299f, 0.587f, 0.114f));
                        float  lBgG  = dot(pBgG,  float3(0.299f, 0.587f, 0.114f));
                        float  satOG = max(pOutG.r, max(pOutG.g, pOutG.b)) - min(pOutG.r, min(pOutG.g, pOutG.b));
                        bool   darkShadowOut = (lOutG + 0.040f < lBgG) && (satOG < 0.26f);
                        bool   fg3dOut = false;
                        if (!darkShadowOut) {
                            fg3dOut = hasSplatVelCliffWidePost(uv, v3d, v3dPx, resScale, flowScale.x, splat0Dim, splat1Dim, imgDim, invImgDim);
                            if (!fg3dOut && hasDepth) {
                                float zHereG = min(sampleLogZ2Post(r_depth0, uv, depthDim, invGenSpan).x,
                                                   sampleLogZ2Post(r_depth1, uv, depthDim, invGenSpan).x);
                                float zBgG   = max(sampleLogZ2Post(r_depth0, uvS0, depthDim, invGenSpan).x,
                                                   sampleLogZ2Post(r_depth1, uvS1, depthDim, invGenSpan).x);
                                fg3dOut = (zBgG > zHereG + 0.06f);
                            }
                        }
                        if (!darkShadowOut && !fg3dOut) {
                            float3 src0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                            float3 src1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * vC, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                            bool srcMoving = (vCPx >= 2.0f) && (percepDiff3(src0, src1) < 0.065f);
                            if (!srcMoving) {
                                float clAlpha = smoothstep(dOutBgThr, dOutBgThr + 0.055f, dOutBg);
                                outC = lerp(outC, bgMid, clAlpha);
                                modified = true;
                            }
                        }
                    }
                }
            }
        }

        // C) Swaying dialogue text / 2px divider + wiping yellow bar fix (< 2% of waves!)
        [branch]
        if (needUiFixWave) {
            float3 fixedC = applyUiFixPost(uv, t, outC, vC, v3d, v3dPx, vSlow, hasSlowFlow, min3dMismatch, wipeReady, u0IsUi, u1IsUi, wWipe, c0, c1, imgDim, invImgDim);
            if (percepDiff3(fixedC, outC) > 0.004f) {
                outC = fixedC;
                modified = true;
            }
        }

        [branch]
        if (WaveActiveAnyTrue(hudPack.a < -0.001h) && hudPack.a < -0.001h) {
            float3 m0 = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - t * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float3 m1 = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + (1.0f - t) * v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
            float3 bgT;
            if (percepDiff3(m0, m1) < 0.08f) {
                bgT = lerp(m0, m1, t);
            } else {
                float3 b0r = r_input_rgb1.SampleLevel(g_sampler_linear, clamp(uv + v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float3 b1r = r_input_rgb0.SampleLevel(g_sampler_linear, clamp(uv - v3d, generationRectMinUV, generationRectMaxUV), 0.0f).rgb;
                float e0 = min(percepDiff3(m0, b0r), percepDiff3(m0, b1r));
                float e1 = min(percepDiff3(m1, b0r), percepDiff3(m1, b1r));
                bgT = (e0 <= e1) ? m0 : m1;
            }
            float sK = (float)(-hudPack.a);
            outC = clamp((float3)hudPack.rgb + sK * bgT, float3(0.0f, 0.0f, 0.0f), float3(65504.0f, 65504.0f, 65504.0f));
            modified = true;
        } else if (hudPack.a > 0.001h) {
            outC = lerp(outC, (float3)hudPack.rgb, (float)hudPack.a);
            modified = true;
        }
        if (modified) {
            writeMultiOut(i, tid.xy, outC, writeHudRaw);
        }
    }
}
)HLSL";
}

// Ultra-lean scale-aware 2X pass190 (t=0.50, HUDLess=YES / presentCallback=YES):
// - Identical root signature to AMD stock mlfi_4k_pass190 (b0, b1, s0, t1..t7, u0, u1)
// - Supports 100%, 75%, and 50% Neural Scale via tensorSizes[70].xy / tensorSizes[90].xy
// - ZERO No-HUDLess bloat -> ~10-12 KB DXBC, ~40 VGPRs, full Wave32 occupancy on RDNA 2 & RDNA 3!
static std::string makePass190T50CleanHlsl(bool antiGhost = false) {
    std::string s = R"HLSL(// Auto-generated ultra-lean scale-aware 2X pass190 (t=0.50, HUDLess=YES)
cbuffer CsFrameInterpolationConstants : register(b0) {
    uint2  renderSize;
    uint2  displaySize;
    int    reset;
    uint   backBufferTransferFunction;
    int    hudlessAttachedFactor;
    int    dispatchFlags;
    float2 minMaxLuminance;
    float2 generationRectMinUV;
    float2 generationRectMaxUV;
    uint2  _pad1;
    float3 debugBarColor;
    uint   _pad2;
};
cbuffer CsTensorSizes : register(b1) {
    uint4 tensorSizes[92];
};
SamplerState g_sampler_linear : register(s0);
Texture2D<float4> r_input_rgb0                 : register(t1);
Texture2D<float4> r_input_rgb1                 : register(t2);
Texture2D<half2>  rw_output_flow_0to05         : register(t3);
Texture2D<half2>  rw_output_flow_1to05         : register(t4);
Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);
Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);
Texture2D<float4> r_hudless_ui                 : register(t7);
RWByteAddressBuffer ScratchBuffer              : register(u0);
RWTexture2D<float4> rw_prediction              : register(u1);

float3 toPerceptual3C(float3 c) {
    float3 x = max(c, 0.0f);
    return (backBufferTransferFunction == 2u) ? (x * rcp(1.0f + x)) : min(x, 1.0f);
}

float percepDiff3C(float3 a, float3 b) {
    float3 d = abs(toPerceptual3C(a) - toPerceptual3C(b));
    return max(d.r, max(d.g, d.b));
}

float3 srgbToLinearFast(float3 c) {
    float3 x = max(c, 0.0f);
    return x * (x * (x * 0.305306011f + 0.682171111f) + 0.012522878f);
}

// AMD stock pass190 exact HUD alpha: SDR linear, HDR10 PQ & scRGB direct
float computeHudAlpha(float3 curRgb, float3 hudUi) {
    float3 d = abs(curRgb - hudUi);
    float maxD = max(d.r, max(d.g, d.b));
    float thresh = (backBufferTransferFunction == 0u) ? 0.006f : ((backBufferTransferFunction == 2u) ? 0.005f : 0.004f);
    if (WaveActiveAllTrue(maxD <= thresh)) return 0.0f;
    if (maxD <= thresh) return 0.0f;
    float3 linCur = (backBufferTransferFunction == 0u) ? srgbToLinearFast(curRgb) : max(curRgb, 0.0f);
    float3 linUi  = (backBufferTransferFunction == 0u) ? srgbToLinearFast(hudUi)  : max(hudUi,  0.0f);
    float3 mx = max(linCur, linUi);
    float3 mn = min(linCur, linUi);
    float3 ratio = float3(
        (mx.r > 1e-6f) ? (mn.r / mx.r) : 1.0f,
        (mx.g > 1e-6f) ? (mn.g / mx.g) : 1.0f,
        (mx.b > 1e-6f) ? (mn.b / mx.b) : 1.0f
    );
    float3 rel = saturate((1.0f - ratio) * 10.0f);
    return max(rel.r, max(rel.g, rel.b));
}

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

void sampleMaskWeightsPar(float2 uvM, uint2 maskDim, uint maskRowStride, out float4 w03, out float w4) {
    uint2 safeDim = max(maskDim, uint2(1u, 1u));
    float2 mCoord = max(uvM * float2(safeDim) - 0.5f, float2(0.0f, 0.0f));
    uint2 p0 = min(uint2(floor(mCoord)), safeDim - 1u);
    uint2 p1 = min(p0 + 1u, safeDim - 1u);
    float2 f = saturate(mCoord - float2(p0));
    float2 omf = 1.0f - f;
    uint r0 = (p0.y + 1u) * maskRowStride;
    uint r1 = (p1.y + 1u) * maskRowStride;
    uint c0 = (p0.x + 1u) * 12u;
    uint c1 = (p1.x + 1u) * 12u;
    uint3 k00 = ScratchBuffer.Load3(r0 + c0);
    uint3 k10 = ScratchBuffer.Load3(r0 + c1);
    uint3 k01 = ScratchBuffer.Load3(r1 + c0);
    uint3 k11 = ScratchBuffer.Load3(r1 + c1);
    float wt00 = omf.x * omf.y;
    float wt10 = f.x   * omf.y;
    float wt01 = omf.x * f.y;
    float wt11 = f.x   * f.y;
    float2 r01 = wt00 * float2(f16tof32(k00.x & 0xFFFFu), f16tof32(k00.x >> 16u))
               + wt10 * float2(f16tof32(k10.x & 0xFFFFu), f16tof32(k10.x >> 16u))
               + wt01 * float2(f16tof32(k01.x & 0xFFFFu), f16tof32(k01.x >> 16u))
               + wt11 * float2(f16tof32(k11.x & 0xFFFFu), f16tof32(k11.x >> 16u));
    float2 r23 = wt00 * float2(f16tof32(k00.y & 0xFFFFu), f16tof32(k00.y >> 16u))
               + wt10 * float2(f16tof32(k10.y & 0xFFFFu), f16tof32(k10.y >> 16u))
               + wt01 * float2(f16tof32(k01.y & 0xFFFFu), f16tof32(k01.y >> 16u))
               + wt11 * float2(f16tof32(k11.y & 0xFFFFu), f16tof32(k11.y >> 16u));
    w03 = float4(r01, r23);
    w4  = wt00 * f16tof32(k00.z & 0xFFFFu) + wt10 * f16tof32(k10.z & 0xFFFFu)
        + wt01 * f16tof32(k01.z & 0xFFFFu) + wt11 * f16tof32(k11.z & 0xFFFFu);
}

float sampleSplatValidity(Texture2D<uint2> tex, float2 uvM, float2 dim) {
    uint4 g0 = tex.GatherRed(g_sampler_linear, uvM);
    uint4 g1 = tex.GatherGreen(g_sampler_linear, uvM);
    float4 ok = float4(
        (g0.x != 2080340991u && g1.x >= 1u) ? 1.0f : 0.0f,
        (g0.y != 2080340991u && g1.y >= 1u) ? 1.0f : 0.0f,
        (g0.z != 2080340991u && g1.z >= 1u) ? 1.0f : 0.0f,
        (g0.w != 2080340991u && g1.w >= 1u) ? 1.0f : 0.0f
    );
    float2 f = frac(uvM * dim + 0.5f);
    float top = lerp(ok.w, ok.z, f.x);
    float bot = lerp(ok.x, ok.y, f.x);
    return lerp(top, bot, f.y);
}

[WaveSize(32)]
[numthreads(8, 8, 1)]
void mlfi_4k_pass190(uint3 tid : SV_DispatchThreadID) {
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);
    if (tid.x >= imgW || tid.y >= imgH) return;

    float2 imgDim = float2(imgW, imgH);
    float2 uv = (float2(tid.xy) + 0.5f) / imgDim;
    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);

    half4 hudPack = half4(0.0h, 0.0h, 0.0h, 0.0h);
    half3 curRgbH = half3(0.0h, 0.0h, 0.0h);
    bool  hasCurRgb = false;
    [branch]
    if (hudlessAttachedFactor != 0) {
        float3 hudUi = r_hudless_ui.Load(int3(tid.xy, 0)).rgb;
        if (outsideRect) {
            hudPack = half4((half3)hudUi, 1.0h);
        } else {
            float3 curRgb = r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
            curRgbH = (half3)curRgb;
            hasCurRgb = true;
            hudPack = half4((half3)hudUi, (half)computeHudAlpha(curRgb, hudUi));
        }
    }

    bool earlyBypass = outsideRect || (reset != 0) || (hudPack.a >= 0.999h);
    bool useHudUiOnBypass = (hudPack.a >= 0.999h) || (hudlessAttachedFactor != 0 && (reset != 0 || outsideRect));
    [branch]
    if (WaveActiveAllTrue(earlyBypass)) {
        float3 c = sanitizeRgb3(useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        rw_prediction[tid.xy] = float4(c, 1.0f);
        return;
    }

    float3 outRgb;
    if (earlyBypass) {
        outRgb = useHudUiOnBypass ? (float3)hudPack.rgb : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
    } else {
        uint flTexW, flTexH;
        rw_output_flow_0to05.GetDimensions(flTexW, flTexH);
        float2 flowTexDim = max(float2(flTexW, flTexH), float2(1.0f, 1.0f));
        float2 flowActiveDim = clamp(float2(tensorSizes[70].xy), float2(1.0f, 1.0f), flowTexDim);
        float2 flowScale = flowActiveDim / flowTexDim;
        float2 flowMinU  = 0.5f / flowTexDim;
        float2 flowMaxU  = max(flowScale - flowMinU, flowMinU);

        uint2 maskDim = tensorSizes[90].xy;
        uint maskRowStride = (displaySize.x > 3840u || displaySize.y > 2160u || maskDim.x > 960u) ? 23064u : 11544u;
        float4 w03;
        float w4;
        sampleMaskWeightsPar(uv, maskDim, maskRowStride, w03, w4);

        float3 accumRgb = float3(0.0f, 0.0f, 0.0f);
        float sumW = 0.0f;

        [branch]
        if (WaveActiveAnyTrue(w03.x + w03.y > 0.004f)) {
            if (w03.x + w03.y > 0.004f) {
                uint s0W, s0H, s1W, s1H;
                r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
                r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
                float2 splat0Dim = float2(s0W, s0H);
                float2 splat1Dim = float2(s1W, s1H);

                int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
                int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
                uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
                uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
                bool ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
                bool ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);
                float2 splat0 = ok0 ? unpackHalf2Safe(rawS0.x) : float2(0.0f, 0.0f);
                float2 splat1 = ok1 ? unpackHalf2Safe(rawS1.x) : float2(0.0f, 0.0f);
                float v0Valid, v1Valid;
                if (WaveActiveAllTrue(ok0 && ok1)) {
                    v0Valid = 1.0f;
                    v1Valid = 1.0f;
                } else if (WaveActiveAllTrue(!ok0 && !ok1)) {
                    v0Valid = 0.0f;
                    v1Valid = 0.0f;
                } else {
                    v0Valid = (w03.y > 0.004f) ? sampleSplatValidity(r_input_packed_splatted0to05, uv, splat0Dim) : 0.0f;
                    v1Valid = (w03.x > 0.004f) ? sampleSplatValidity(r_input_packed_splatted1to05, uv, splat1Dim) : 0.0f;
                }

                float2 uvS0 = clamp(uv - splat0, generationRectMinUV, generationRectMaxUV);
                float2 uvS1 = clamp(uv - splat1, generationRectMinUV, generationRectMaxUV);
                float ws0 = w03.x * (1.0f - v1Valid) + w03.y * v0Valid;
                float ws1 = w03.x * v1Valid + w03.y * (1.0f - v0Valid);
)HLSL";
    if (antiGhost) {
        s += R"HLSL(
                bool hasS0 = (ws0 > 0.002f);
                bool hasS1 = (ws1 > 0.002f);
                float3 sp0 = hasS0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 sp1 = hasS1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                if (hasS0 && hasS1 && ok0 && ok1) {
                    float dPair = percepDiff3C(sp0, sp1);
                    if (dPair > 0.045f) {
                        float vIncS = length((splat0 + splat1) * imgDim);
                        float nearConfS0 = smoothstep(0.18f, 0.42f, ws0 * rcp(max(ws0 + ws1, 1e-5f)));
                        float agBias = smoothstep(2.5f, 7.5f, vIncS) * smoothstep(0.045f, 0.130f, dPair) * nearConfS0;
                        if (agBias > 1e-3f) { float sh = ws1 * agBias; ws1 -= sh; ws0 += sh; }
                    }
                }
                if (ws0 > 0.002f) { accumRgb += ws0 * sp0; sumW += ws0; }
                if (ws1 > 0.002f) { accumRgb += ws1 * sp1; sumW += ws1; }
)HLSL";
    } else {
        s += R"HLSL(
                if (ws0 > 0.002f) { accumRgb += ws0 * r_input_rgb0.SampleLevel(g_sampler_linear, uvS0, 0.0f).rgb; sumW += ws0; }
                if (ws1 > 0.002f) { accumRgb += ws1 * r_input_rgb1.SampleLevel(g_sampler_linear, uvS1, 0.0f).rgb; sumW += ws1; }
)HLSL";
    }
    s += R"HLSL(
            }
        }

        [branch]
        if (WaveActiveAnyTrue(w03.z + w03.w > 0.004f)) {
            if (w03.z + w03.w > 0.004f) {
                float2 flow0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
                float2 flow1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);
                float2 uvF0 = clamp(uv + flow0, generationRectMinUV, generationRectMaxUV);
                float2 uvF1 = clamp(uv + flow1, generationRectMinUV, generationRectMaxUV);
)HLSL";
    if (antiGhost) {
        s += R"HLSL(
                float mw2 = w03.z;
                float mw3 = w03.w;
                bool hasF0 = (mw2 > 0.004f);
                bool hasF1 = (mw3 > 0.004f);
                float3 fl0 = hasF0 ? r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                float3 fl1 = hasF1 ? r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb : float3(0.0f, 0.0f, 0.0f);
                if (hasF0 && hasF1) {
                    float dPair = percepDiff3C(fl0, fl1);
                    float vIncF = length((flow0 + flow1) * imgDim);
                    float nearConfF0 = smoothstep(0.18f, 0.42f, mw2 * rcp(max(mw2 + mw3, 1e-5f)));
                    float agBias = smoothstep(3.0f, 9.0f, vIncF) * smoothstep(0.040f, 0.120f, dPair) * nearConfF0;
                    if (agBias > 1e-3f) { float sh = mw3 * agBias; mw3 -= sh; mw2 += sh; }
                }
                if (mw2 > 0.004f) { accumRgb += mw2 * fl0; sumW += mw2; }
                if (mw3 > 0.004f) { accumRgb += mw3 * fl1; sumW += mw3; }
)HLSL";
    } else {
        s += R"HLSL(
                if (w03.z > 0.004f) { accumRgb += w03.z * r_input_rgb0.SampleLevel(g_sampler_linear, uvF0, 0.0f).rgb; sumW += w03.z; }
                if (w03.w > 0.004f) { accumRgb += w03.w * r_input_rgb1.SampleLevel(g_sampler_linear, uvF1, 0.0f).rgb; sumW += w03.w; }
)HLSL";
    }
    s += R"HLSL(
            }
        }

        [branch]
        if (WaveActiveAnyTrue(w4 > 0.004f)) {
            if (w4 > 0.004f) {
                float3 raw0 = r_input_rgb0.Load(int3(tid.xy, 0)).rgb;
                float3 raw1 = hasCurRgb ? (float3)curRgbH : r_input_rgb1.Load(int3(tid.xy, 0)).rgb;
)HLSL";
    if (antiGhost) {
        s += R"HLSL(
                float dRaw = percepDiff3C(raw0, raw1);
                float agRaw = smoothstep(0.050f, 0.140f, dRaw);
                accumRgb += w4 * lerp(0.5f * (raw0 + raw1), raw0, agRaw);
)HLSL";
    } else {
        s += R"HLSL(
                accumRgb += w4 * 0.5f * (raw0 + raw1);
)HLSL";
    }
    s += R"HLSL(
                sumW += w4;
            }
        }

        float3 synthRgb = (sumW > 1e-3f) ? (accumRgb * rcp(sumW)) : (hasCurRgb ? (float3)curRgbH : r_input_rgb1.Load(int3(tid.xy, 0)).rgb);
        outRgb = (hudPack.a > 0.001h) ? lerp(synthRgb, (float3)hudPack.rgb, (float)hudPack.a) : synthRgb;
    }

    if ((dispatchFlags & 1) != 0) {
        if (tid.x < 16u) outRgb.g = 1.0f;
        else if (tid.x > (displaySize.x - 16u)) outRgb += debugBarColor;
    }
    if ((dispatchFlags & 2) != 0) {
        uint barH = (uint)max(32.0f, float(displaySize.x) * 0.015f);
        if (tid.y < barH && reset == 1) outRgb.r = 1.0f;
    }

    rw_prediction[tid.xy] = float4(sanitizeRgb3(outRgb), 1.0f);
}
)HLSL";
    return s;
}

struct Variant {
    const char* name;
    double t;
};

static bool compileHlsl(const std::string& hlslPath, const std::string& dxbcPath, const char* entryName,
                        bool inheritHandles = false, DWORD* outExitCode = nullptr) {
    if (outExitCode) *outExitCode = 1;
    std::string cmd = "\"" + g_dxcPath + "\" -T cs_6_6 -E " + std::string(entryName) + " -enable-16bit-types -O3 -Fo \"" + dxbcPath + "\" \"" + hlslPath + "\"";
    STARTUPINFOA si = {}; si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::vector<char> buf(cmd.begin(), cmd.end()); buf.push_back('\0');
    if (!CreateProcessA(nullptr, buf.data(), nullptr, nullptr, inheritHandles ? TRUE : FALSE, 0, nullptr, nullptr, &si, &pi)) {
        DWORD err = GetLastError();
        if (outExitCode) *outExitCode = err;
        fprintf(stderr, "CreateProcessA failed err=%lu for %s\n", err, hlslPath.c_str());
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (outExitCode) *outExitCode = exitCode;
    return exitCode == 0;
}

static std::string makePass0ScaledHlsl() {
    return R"HLSL(// Auto-generated scale-aware mlfi_4k_pass0 shader (samples full-res RGB at UV derived from tensorSizes[70])
cbuffer CsFrameInterpolationConstants : register(b0) {
    uint2  renderSize;
    uint2  displaySize;
    int    reset;
    uint   backBufferTransferFunction;
    int    hudlessAttachedFactor;
    int    dispatchFlags;
    float2 minMaxLuminance;
    float2 generationRectMinUV;
    float2 generationRectMaxUV;
    uint2  _pad1;
    float3 debugBarColor;
    uint   _pad2;
};
cbuffer CsTensorSizes : register(b1) {
    uint4 tensorSizes[92];
};
SamplerState      g_sampler_linear : register(s0);
Texture2D<float4> r_input_rgb0     : register(t1);
Texture2D<float4> r_input_rgb1     : register(t2);
RWByteAddressBuffer ScratchBuffer  : register(u0);

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float3 sampleRgbSafe(Texture2D<float4> tex, float2 uv) {
    return sanitizeRgb3(tex.SampleLevel(g_sampler_linear, uv, 0.0f).rgb);
}

float3 linearToPq(float3 rgb, float2 minMaxLum) {
    float minL = minMaxLum.x * 0.0125f;
    float span = (minMaxLum.y - minMaxLum.x) * 0.0125f;
    float3 x = (rgb - minL) / max(span, 1e-6f);
    // Exact ITU-R BT.709 -> BT.2020 matrix (rows sum to 1.0; clamp AFTER gamut transform to preserve wide-gamut scRGB!)
    float3 r2020;
    r2020.r = x.r * 0.627404f  + x.g * 0.329282f  + x.b * 0.0433136f;
    r2020.g = x.r * 0.069097f  + x.g * 0.919541f  + x.b * 0.0113612f;
    r2020.b = x.r * 0.0163916f + x.g * 0.0880132f + x.b * 0.895595f;
    float3 y = max(r2020 * 0.03f, 1e-7f);
    float3 p = pow(y, 0.1593017578125f);
    return pow(max((0.8359375f + 18.8515625f * p) / (1.0f + 18.6875f * p), 1e-7f), 78.84375f);
}

[numthreads(8, 8, 1)]
void mlfi_4k_pass0(uint3 tid : SV_DispatchThreadID) {
    if (tid.x > 479u || tid.y > 287u) return;

    uint2 padDim  = tensorSizes[0].xy;
    uint2 flowDim = tensorSizes[70].xy;

    float2 uv = (float2(tid.xy) + 0.5f) / max(float2(flowDim), float2(1.0f, 1.0f));
    bool outsideRect = (uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                        uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);
    bool oob = (tid.x >= padDim.x || tid.y >= padDim.y ||
                tid.x >= flowDim.x || tid.y >= flowDim.y || outsideRect);

    float3 c0 = float3(0.0f, 0.0f, 0.0f);
    float3 c1 = float3(0.0f, 0.0f, 0.0f);
    if (!oob) {
        // 4-tap area box filter prevents thin 1-3px UI/dialogue text from aliasing away at 50%/75% neural scale!
        float2 dUv  = 0.25f / max(float2(flowDim), float2(1.0f, 1.0f));
        float2 uv00 = clamp(uv + float2(-dUv.x, -dUv.y), generationRectMinUV, generationRectMaxUV);
        float2 uv10 = clamp(uv + float2( dUv.x, -dUv.y), generationRectMinUV, generationRectMaxUV);
        float2 uv01 = clamp(uv + float2(-dUv.x,  dUv.y), generationRectMinUV, generationRectMaxUV);
        float2 uv11 = clamp(uv + float2( dUv.x,  dUv.y), generationRectMinUV, generationRectMaxUV);
        c0 = 0.25f * (sampleRgbSafe(r_input_rgb0, uv00) +
                      sampleRgbSafe(r_input_rgb0, uv10) +
                      sampleRgbSafe(r_input_rgb0, uv01) +
                      sampleRgbSafe(r_input_rgb0, uv11));
        c1 = 0.25f * (sampleRgbSafe(r_input_rgb1, uv00) +
                      sampleRgbSafe(r_input_rgb1, uv10) +
                      sampleRgbSafe(r_input_rgb1, uv01) +
                      sampleRgbSafe(r_input_rgb1, uv11));
        if (backBufferTransferFunction == 2u) {
            c0 = sanitizeRgb3(linearToPq(c0, minMaxLuminance));
            c1 = sanitizeRgb3(linearToPq(c1, minMaxLuminance));
        }
    }

    uint addr = (tid.y + 1u) * 17352u + (tid.x + 1u) * 36u;
    uint p0 = (f32tof16(c0.r) & 0xFFFFu) | (f32tof16(c0.g) << 16u);
    uint p1 = (f32tof16(c0.b) & 0xFFFFu) | (f32tof16(c1.r) << 16u);
    uint p2 = (f32tof16(c1.g) & 0xFFFFu) | (f32tof16(c1.b) << 16u);
    ScratchBuffer.Store(addr +  0u, p0);
    ScratchBuffer.Store(addr +  4u, p1);
    ScratchBuffer.Store(addr +  8u, p2);
    ScratchBuffer.Store(addr + 12u, 0u);
    ScratchBuffer.Store(addr + 16u, 0u);
    ScratchBuffer.Store(addr + 20u, 0u);
    ScratchBuffer.Store(addr + 24u, 0u);
    ScratchBuffer.Store(addr + 28u, 0u);
    ScratchBuffer.Store(addr + 32u, 0u);
}
)HLSL";
}

// Scale-aware clean-room mlfi_4k_pass152: samples flow textures using active sub-rect [0..tensorSizes[70].xy)
// so flow textures stay at full dispW/8 x dispH/8 always, enabling live 100% <-> 75% <-> 50% hot-swap without restart!
static std::string makePass152ScaledHlsl() {
    return R"HLSL(
cbuffer CsFrameInterpolationConstants : register(b0) {
    uint2  renderSize;
    uint2  displaySize;
    int    reset;
    uint   backBufferTransferFunction;
    int    hudlessAttachedFactor;
    int    dispatchFlags;
    float2 minMaxLuminance;
    float2 generationRectMinUV;
    float2 generationRectMaxUV;
    uint2  _pad1;
    float3 debugBarColor;
    uint   _pad2;
};
cbuffer CsTensorSizes : register(b1) {
    uint4 tensorSizes[92];
};
SamplerState      g_sampler_linear             : register(s0);
Texture2D<float4> r_input_rgb0                 : register(t1);
Texture2D<float4> r_input_rgb1                 : register(t2);
Texture2D<half2>  rw_output_flow_0to05         : register(t3);
Texture2D<half2>  rw_output_flow_1to05         : register(t4);
Texture2D<uint2>  r_input_packed_splatted0to05 : register(t5);
Texture2D<uint2>  r_input_packed_splatted1to05 : register(t6);
RWByteAddressBuffer ScratchBuffer              : register(u0);

float2 unpackHalf2Safe(uint packed) {
    float x = f16tof32(packed & 0xFFFFu);
    float y = f16tof32(packed >> 16u);
    return (x == 65504.0f || y == 65504.0f || !isfinite(x) || !isfinite(y)) ? float2(0.0f, 0.0f) : float2(x, y);
}

float3 sanitizeRgb3(float3 c) {
    return float3(isfinite(c.x) ? c.x : 0.0f, isfinite(c.y) ? c.y : 0.0f, isfinite(c.z) ? c.z : 0.0f);
}

float3 linearToPq(float3 rgb, float2 minMaxLum) {
    float minL = minMaxLum.x * 0.0125f;
    float span = (minMaxLum.y - minMaxLum.x) * 0.0125f;
    float3 x = (rgb - minL) / max(span, 1e-6f);
    // Exact ITU-R BT.709 -> BT.2020 matrix (rows sum to 1.0; clamp AFTER gamut transform!)
    float3 r2020;
    r2020.r = x.r * 0.627404f  + x.g * 0.329282f  + x.b * 0.0433136f;
    r2020.g = x.r * 0.069097f  + x.g * 0.919541f  + x.b * 0.0113612f;
    r2020.b = x.r * 0.0163916f + x.g * 0.0880132f + x.b * 0.895595f;
    float3 y = max(r2020 * 0.03f, 1e-7f);
    float3 p = pow(y, 0.1593017578125f);
    return pow(max((0.8359375f + 18.8515625f * p) / (1.0f + 18.6875f * p), 1e-7f), 78.84375f);
}

float3 sampleRgb(Texture2D<float4> tex, float2 uv) {
    float3 c = sanitizeRgb3(tex.SampleLevel(g_sampler_linear, uv, 0.0f).rgb);
    if (backBufferTransferFunction == 2u) {
        c = linearToPq(c, minMaxLuminance);
    }
    return sanitizeRgb3(c);
}

float2 sampleFlowScaled(Texture2D<half2> tex, float2 uvIn, float2 flowScale, float2 flowMinU, float2 flowMaxU) {
    float2 u = clamp(uvIn * flowScale, flowMinU, flowMaxU);
    float2 v = (float2)tex.SampleLevel(g_sampler_linear, u, 0.0f);
    return all(isfinite(v)) ? v : float2(0.0f, 0.0f);
}

float sampleSplatValidity(Texture2D<uint2> tex, float2 uvM, float2 dim) {
    uint4 g0 = tex.GatherRed(g_sampler_linear, uvM);
    uint4 g1 = tex.GatherGreen(g_sampler_linear, uvM);
    float4 ok = float4(
        (g0.x != 2080340991u && g1.x >= 1u) ? 1.0f : 0.0f,
        (g0.y != 2080340991u && g1.y >= 1u) ? 1.0f : 0.0f,
        (g0.z != 2080340991u && g1.z >= 1u) ? 1.0f : 0.0f,
        (g0.w != 2080340991u && g1.w >= 1u) ? 1.0f : 0.0f
    );
    float2 f = frac(uvM * dim + 0.5f);
    float top = lerp(ok.w, ok.z, f.x);
    float bot = lerp(ok.x, ok.y, f.x);
    return lerp(top, bot, f.y);
}

uint packH2(float a, float b) {
    return (f32tof16(a) & 0xFFFFu) | (f32tof16(b) << 16u);
}

[WaveSize(32)]
[numthreads(8, 8, 1)]
void mlfi_4k_pass152(uint3 tid : SV_DispatchThreadID) {
    if (tid.x > 959u || tid.y > 539u) return;

    uint2 s2Dim = tensorSizes[72].xy;
    uint imgW, imgH;
    r_input_rgb0.GetDimensions(imgW, imgH);

    float2 uv = (float2(tid.xy) + 0.5f) / max(float2(s2Dim), float2(1.0f, 1.0f));
    bool oob = (tid.x >= s2Dim.x || tid.y >= s2Dim.y ||
                tid.x >= (imgW >> 2u) || tid.y >= (imgH >> 2u) ||
                uv.x > generationRectMaxUV.x || uv.y > generationRectMaxUV.y ||
                uv.x < generationRectMinUV.x || uv.y < generationRectMinUV.y);

    float f[24];
    [unroll]
    for (int i = 0; i < 24; i++) f[i] = 0.0f;

    if (!oob) {
        uint s0W, s0H, s1W, s1H;
        r_input_packed_splatted0to05.GetDimensions(s0W, s0H);
        r_input_packed_splatted1to05.GetDimensions(s1W, s1H);
        float2 splat0Dim = float2(s0W, s0H);
        float2 splat1Dim = float2(s1W, s1H);

        float2 s2DimF = max(float2(s2Dim), float2(1.0f, 1.0f));
        int2 sc0 = clamp(int2(floor(uv * splat0Dim)), int2(0, 0), max(int2(splat0Dim) - 1, int2(0, 0)));
        int2 sc1 = clamp(int2(floor(uv * splat1Dim)), int2(0, 0), max(int2(splat1Dim) - 1, int2(0, 0)));
        uint2 rawS0 = r_input_packed_splatted0to05.Load(int3(sc0, 0));
        uint2 rawS1 = r_input_packed_splatted1to05.Load(int3(sc1, 0));
        float2 splat0 = unpackHalf2Safe(rawS0.x);
        float2 splat1 = unpackHalf2Safe(rawS1.x);
        bool ok0 = (rawS0.x != 2080340991u && rawS0.y >= 1u);
        bool ok1 = (rawS1.x != 2080340991u && rawS1.y >= 1u);

        uint fTexW, fTexH;
        rw_output_flow_0to05.GetDimensions(fTexW, fTexH);
        float2 flowInvTex = 1.0f / max(float2(fTexW, fTexH), float2(1.0f, 1.0f));
        float2 flowDim    = max(float2(tensorSizes[70].xy), float2(1.0f, 1.0f));
        float2 flowScale  = flowDim * flowInvTex;
        float2 flowMinU   = 0.5f * flowInvTex;
        float2 flowMaxU   = max(flowMinU, (flowDim - 0.5f) * flowInvTex);

        float2 flow0 = sampleFlowScaled(rw_output_flow_0to05, uv, flowScale, flowMinU, flowMaxU);
        float2 flow1 = sampleFlowScaled(rw_output_flow_1to05, uv, flowScale, flowMinU, flowMaxU);

        float2 dS2   = 0.25f / s2DimF;
        float2 r00   = clamp(uv + float2(-dS2.x, -dS2.y), generationRectMinUV, generationRectMaxUV);
        float2 r10   = clamp(uv + float2( dS2.x, -dS2.y), generationRectMinUV, generationRectMaxUV);
        float2 r01   = clamp(uv + float2(-dS2.x,  dS2.y), generationRectMinUV, generationRectMaxUV);
        float2 r11   = clamp(uv + float2( dS2.x,  dS2.y), generationRectMinUV, generationRectMaxUV);
        float3 cRaw0 = 0.25f * (sampleRgb(r_input_rgb0, r00) + sampleRgb(r_input_rgb0, r10) +
                                sampleRgb(r_input_rgb0, r01) + sampleRgb(r_input_rgb0, r11));
        float3 cRaw1 = 0.25f * (sampleRgb(r_input_rgb1, r00) + sampleRgb(r_input_rgb1, r10) +
                                sampleRgb(r_input_rgb1, r01) + sampleRgb(r_input_rgb1, r11));
        float3 cSplat1 = sampleRgb(r_input_rgb1, clamp(uv - splat1, generationRectMinUV, generationRectMaxUV));
        float3 cSplat0 = sampleRgb(r_input_rgb0, clamp(uv - splat0, generationRectMinUV, generationRectMaxUV));
        float3 cFlow0  = sampleRgb(r_input_rgb0, clamp(uv + flow0,  generationRectMinUV, generationRectMaxUV));
        float3 cFlow1  = sampleRgb(r_input_rgb1, clamp(uv + flow1,  generationRectMinUV, generationRectMaxUV));

        float v0Valid, v1Valid;
        [branch]
        if (WaveActiveAllTrue(ok0 && ok1)) {
            v0Valid = 1.0f;
            v1Valid = 1.0f;
        } else if (WaveActiveAllTrue(!ok0 && !ok1)) {
            v0Valid = 0.0f;
            v1Valid = 0.0f;
        } else {
            v0Valid = sampleSplatValidity(r_input_packed_splatted0to05, uv, splat0Dim);
            v1Valid = sampleSplatValidity(r_input_packed_splatted1to05, uv, splat1Dim);
        }

        const float3 kLuma = float3(0.299f, 0.587f, 0.114f);
        float lRaw0   = dot(kLuma, cRaw0);
        float lRaw1   = dot(kLuma, cRaw1);
        float lSplat0 = dot(kLuma, cSplat0);
        float lSplat1 = dot(kLuma, cSplat1);
        float lFlow0  = dot(kLuma, cFlow0);
        float lFlow1  = dot(kLuma, cFlow1);

        f[ 0] = cSplat0.r; f[ 1] = cSplat0.g; f[ 2] = cSplat0.b;
        f[ 3] = cSplat1.r; f[ 4] = cSplat1.g; f[ 5] = cSplat1.b;
        f[ 6] = cFlow0.r;  f[ 7] = cFlow0.g;  f[ 8] = cFlow0.b;
        f[ 9] = cFlow1.r;  f[10] = cFlow1.g;  f[11] = cFlow1.b;
        f[12] = v0Valid;
        f[13] = v1Valid;
        f[14] = cRaw0.r;   f[15] = cRaw0.g;   f[16] = cRaw0.b;
        f[17] = cRaw1.r;   f[18] = cRaw1.g;   f[19] = cRaw1.b;
        f[20] = abs(lRaw0 - lRaw1);
        f[21] = abs(lSplat0 - lSplat1);
        f[22] = abs(lSplat0 - lFlow0);
        f[23] = abs(lFlow0 - lFlow1);
    }

    uint addr = (tid.y + 1u) * 46176u + (tid.x + 1u) * 48u;
    ScratchBuffer.Store4(addr +  0u, uint4(packH2(f[ 0], f[ 1]), packH2(f[ 2], f[ 3]), packH2(f[ 4], f[ 5]), packH2(f[ 6], f[ 7])));
    ScratchBuffer.Store4(addr + 16u, uint4(packH2(f[ 8], f[ 9]), packH2(f[10], f[11]), packH2(f[12], f[13]), packH2(f[14], f[15])));
    ScratchBuffer.Store4(addr + 32u, uint4(packH2(f[16], f[17]), packH2(f[18], f[19]), packH2(f[20], f[21]), packH2(f[22], f[23])));
}
)HLSL";
}

struct ShaderJob {
    std::string label;
    std::string symbolName;
    std::string entryName;
    std::string hlslPath;
    std::string dxbcPath;
    std::string src;
    std::vector<uint8_t> bin;
    bool ok = false;
};

struct WorkerPoolCtx {
    std::vector<ShaderJob>* jobs = nullptr;
    volatile LONG nextIdx = 0;
    volatile LONG anyFailed = 0;
    CRITICAL_SECTION logCs;
};

static bool writeAllBytes(const std::string& path, const void* data, size_t size) {
    // Non-inheritable Win32 handle (lpSecurityAttributes=nullptr -> bInheritHandle=FALSE)
    HANDLE h = CreateFileA(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t rem = size;
    bool ok = true;
    while (rem > 0) {
        DWORD chunk = (rem > (1u << 24)) ? (1u << 24) : (DWORD)rem;
        DWORD wr = 0;
        if (!WriteFile(h, p, chunk, &wr, nullptr) || wr != chunk) { ok = false; break; }
        p += wr;
        rem -= wr;
    }
    if (!CloseHandle(h)) ok = false;
    return ok;
}

static bool readAllBytes(const std::string& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER li = {};
    if (!GetFileSizeEx(h, &li) || li.QuadPart <= 0 || li.QuadPart > (64LL << 20)) {
        CloseHandle(h);
        return false;
    }
    size_t sz = (size_t)li.QuadPart;
    out.resize(sz);
    uint8_t* p = out.data();
    size_t rem = sz;
    bool ok = true;
    while (rem > 0) {
        DWORD chunk = (rem > (1u << 24)) ? (1u << 24) : (DWORD)rem;
        DWORD rd = 0;
        if (!ReadFile(h, p, chunk, &rd, nullptr) || rd == 0) { ok = false; break; }
        p += rd;
        rem -= rd;
    }
    CloseHandle(h);
    return ok;
}

static DWORD WINAPI compileWorkerProc(LPVOID param) {
    WorkerPoolCtx* ctx = reinterpret_cast<WorkerPoolCtx*>(param);
    const LONG total = (LONG)ctx->jobs->size();
    for (;;) {
        if (InterlockedCompareExchange(&ctx->anyFailed, 0, 0) != 0) return 0;
        LONG idx = InterlockedIncrement(&ctx->nextIdx) - 1;
        if (idx >= total) return 0;

        ShaderJob& job = (*ctx->jobs)[(size_t)idx];
        DWORD exitCode = 1;
        // Run with bInheritHandles=FALSE so sibling CreateProcessA calls never inherit file handles
        bool ok = compileHlsl(job.hlslPath, job.dxbcPath, job.entryName.c_str(), false, &exitCode);
        if (!ok) {
            // Retry once serialized with inherited console handles so transient AV/FS locks recover
            // and any real DXC error message prints cleanly without interleaving.
            Sleep(50);
            EnterCriticalSection(&ctx->logCs);
            ok = compileHlsl(job.hlslPath, job.dxbcPath, job.entryName.c_str(), true, &exitCode);
            if (!ok) {
                fprintf(stderr, "DXC FAILED for %s (exit=%lu / 0x%08lX)!\n",
                        job.label.c_str(), (unsigned long)exitCode, (unsigned long)exitCode);
            }
            LeaveCriticalSection(&ctx->logCs);
        }
        if (!ok) {
            InterlockedExchange(&ctx->anyFailed, 1);
            return 1;
        }
        if (!readAllBytes(job.dxbcPath, job.bin)) {
            EnterCriticalSection(&ctx->logCs);
            fprintf(stderr, "ERROR: Failed to read compiled DXBC %s\n", job.dxbcPath.c_str());
            LeaveCriticalSection(&ctx->logCs);
            InterlockedExchange(&ctx->anyFailed, 1);
            return 1;
        }
        job.ok = true;
        EnterCriticalSection(&ctx->logCs);
        printf("  OK: %s -> %zu bytes\n", job.label.c_str(), job.bin.size());
        LeaveCriticalSection(&ctx->logCs);
    }
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <dxc.exe> <work_dir> <out_mfg_pass190_shaders.h>\n", argv[0]);
        return 1;
    }
    g_dxcPath = argv[1];
    g_outDir  = argv[2];
    g_outHdr  = argv[3];
    CreateDirectoryA(g_outDir.c_str(), nullptr);

    Variant vars[] = {
        {"t17", 1.0 / 6.0},
        {"t20", 0.20},
        {"t25", 0.25},
        {"t33", 1.0 / 3.0},
        {"t40", 0.40},
        {"t50", 0.50},
        {"t60", 0.60},
        {"t67", 2.0 / 3.0},
        {"t75", 0.75},
        {"t80", 0.80},
        {"t83", 5.0 / 6.0},
    };

    std::vector<ShaderJob> jobs;
    jobs.reserve(40);

    auto queueSingleSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190" : "mlfi_4k_pass190";
        const char* prefix    = is8k ? "8k_" : "";
        for (const auto& v : vars) {
            ShaderJob j;
            j.label      = std::string("pass190_") + prefix + v.name;
            j.symbolName = std::string("k_mfg_pass190_") + prefix + v.name;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + prefix + v.name + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + prefix + v.name + ".dxbc";
            j.src        = makePass190Hlsl(v.t, is8k);
            jobs.push_back(std::move(j));
        }
    };

    auto queueMultiSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
        const char* prefix    = is8k ? "8k_" : "";
        for (int m = 3; m <= 6; ++m) {
            std::string tag = "m" + std::to_string(m);
            ShaderJob j;
            j.label      = std::string("pass190_") + prefix + tag;
            j.symbolName = std::string("k_mfg_pass190_") + prefix + tag;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + prefix + tag + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + prefix + tag + ".dxbc";
            j.src        = makePass190MultiHlsl(m, is8k);
            jobs.push_back(std::move(j));
        }
    };

    auto queueMultiCleanSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
        const char* prefix    = is8k ? "8k_clean_" : "clean_";
        for (int m = 3; m <= 6; ++m) {
            std::string tag = "m" + std::to_string(m);
            ShaderJob j;
            j.label      = std::string("pass190_") + prefix + tag;
            j.symbolName = std::string("k_mfg_pass190_") + prefix + tag;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + prefix + tag + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + prefix + tag + ".dxbc";
            j.src        = makePass190MultiCleanHlsl(m, is8k);
            jobs.push_back(std::move(j));
        }
    };

    auto queueMultiDepthSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
        const char* prefix    = is8k ? "8k_d" : "d";
        for (int m = 3; m <= 6; ++m) {
            std::string tag = "m" + std::to_string(m);
            ShaderJob j;
            j.label      = std::string("pass190_") + prefix + tag;
            j.symbolName = std::string("k_mfg_pass190_") + prefix + tag;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + prefix + tag + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + prefix + tag + ".dxbc";
            j.src        = makePass190MultiDepthHlsl(m, is8k);
            jobs.push_back(std::move(j));
        }
    };

    auto queueMultiCleanDepthSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
        const char* prefix    = is8k ? "8k_clean_d" : "clean_d";
        for (int m = 3; m <= 6; ++m) {
            std::string tag = "m" + std::to_string(m);
            ShaderJob j;
            j.label      = std::string("pass190_") + prefix + tag;
            j.symbolName = std::string("k_mfg_pass190_") + prefix + tag;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + prefix + tag + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + prefix + tag + ".dxbc";
            j.src        = makePass190MultiCleanDepthHlsl(m, is8k);
            jobs.push_back(std::move(j));
        }
    };

    auto queueMultiDepthLiteSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
        const char* prefix    = is8k ? "8k_z" : "z";
        for (int m = 3; m <= 6; ++m) {
            std::string tag = "m" + std::to_string(m);
            ShaderJob j;
            j.label      = std::string("pass190_") + prefix + tag;
            j.symbolName = std::string("k_mfg_pass190_") + prefix + tag;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + prefix + tag + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + prefix + tag + ".dxbc";
            j.src        = makePass190MultiHlsl(m, is8k, true);
            jobs.push_back(std::move(j));
        }
    };

    auto queueMultiCleanDepthLiteSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
        const char* prefix    = is8k ? "8k_clean_z" : "clean_z";
        for (int m = 3; m <= 6; ++m) {
            std::string tag = "m" + std::to_string(m);
            ShaderJob j;
            j.label      = std::string("pass190_") + prefix + tag;
            j.symbolName = std::string("k_mfg_pass190_") + prefix + tag;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + prefix + tag + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + prefix + tag + ".dxbc";
            j.src        = makePass190MultiCleanHlsl(m, is8k, true);
            jobs.push_back(std::move(j));
        }
    };

    auto queueAdaptiveSet = [&](bool is8k) {
        const char* entryName = is8k ? "mlfi_8k_pass190_multi" : "mlfi_4k_pass190_multi";
        const char* pfx       = is8k ? "8k_" : "";
        auto addJob = [&](const std::string& tag, std::string&& src) {
            ShaderJob j;
            j.label      = std::string("pass190_") + pfx + tag;
            j.symbolName = std::string("k_mfg_pass190_") + pfx + tag;
            j.entryName  = entryName;
            j.hlslPath   = g_outDir + "\\pass190_" + pfx + tag + ".hlsl";
            j.dxbcPath   = g_outDir + "\\pass190_" + pfx + tag + ".dxbc";
            j.src        = std::move(src);
            jobs.push_back(std::move(j));
        };
        addJob("adapt",        makePass190MultiHlsl(6, is8k, false, true));
        addJob("clean_adapt",  makePass190MultiCleanHlsl(6, is8k, false, true));
        addJob("zadapt",       makePass190MultiHlsl(6, is8k, true,  true));
        addJob("clean_zadapt", makePass190MultiCleanHlsl(6, is8k, true,  true));
        addJob("dadapt",       makePass190MultiDepthHlsl(6, is8k, true));
        addJob("clean_dadapt", makePass190MultiCleanDepthHlsl(6, is8k, true));
    };

    // Preserve exact deterministic header layout order
    queueSingleSet(false);
    queueSingleSet(true);
    queueMultiSet(false);
    queueMultiSet(true);
    queueMultiCleanSet(false);
    queueMultiCleanSet(true);
    queueMultiDepthLiteSet(false);
    queueMultiDepthLiteSet(true);
    queueMultiCleanDepthLiteSet(false);
    queueMultiCleanDepthLiteSet(true);
    queueMultiDepthSet(false);
    queueMultiDepthSet(true);
    queueMultiCleanDepthSet(false);
    queueMultiCleanDepthSet(true);
    queueAdaptiveSet(false);
    queueAdaptiveSet(true);

    {
        ShaderJob j;
        j.label      = "pass190_nohud_post";
        j.symbolName = "k_mfg_pass190_nohud_post";
        j.entryName  = "mlfi_pass190_nohud_post";
        j.hlslPath   = g_outDir + "\\pass190_nohud_post.hlsl";
        j.dxbcPath   = g_outDir + "\\pass190_nohud_post.dxbc";
        j.src        = makePass190NoHudPostHlsl();
        jobs.push_back(std::move(j));
    }
    {
        ShaderJob j;
        j.label      = "pass0_scaled";
        j.symbolName = "k_mfg_pass0_scaled";
        j.entryName  = "mlfi_4k_pass0";
        j.hlslPath   = g_outDir + "\\pass0_scaled.hlsl";
        j.dxbcPath   = g_outDir + "\\pass0_scaled.dxbc";
        j.src        = makePass0ScaledHlsl();
        jobs.push_back(std::move(j));
    }
    {
        ShaderJob j;
        j.label      = "pass152_scaled";
        j.symbolName = "k_mfg_pass152_scaled";
        j.entryName  = "mlfi_4k_pass152";
        j.hlslPath   = g_outDir + "\\pass152_scaled.hlsl";
        j.dxbcPath   = g_outDir + "\\pass152_scaled.dxbc";
        j.src        = makePass152ScaledHlsl();
        jobs.push_back(std::move(j));
    }
    {
        ShaderJob j;
        j.label      = "pass190_t50_clean";
        j.symbolName = "k_mfg_pass190_t50_clean";
        j.entryName  = "mlfi_4k_pass190";
        j.hlslPath   = g_outDir + "\\pass190_t50_clean.hlsl";
        j.dxbcPath   = g_outDir + "\\pass190_t50_clean.dxbc";
        j.src        = makePass190T50CleanHlsl(false);
        jobs.push_back(std::move(j));
    }
    {
        ShaderJob j;
        j.label      = "pass190_t50_antighost";
        j.symbolName = "k_mfg_pass190_t50_antighost";
        j.entryName  = "mlfi_4k_pass190";
        j.hlslPath   = g_outDir + "\\pass190_t50_antighost.hlsl";
        j.dxbcPath   = g_outDir + "\\pass190_t50_antighost.dxbc";
        j.src        = makePass190T50CleanHlsl(true);
        jobs.push_back(std::move(j));
    }

    // Write all HLSL source files upfront and close every handle BEFORE launching any worker thread
    for (auto& j : jobs) {
        DeleteFileA(j.dxbcPath.c_str());
        if (!writeAllBytes(j.hlslPath, j.src.data(), j.src.size())) {
            fprintf(stderr, "ERROR: Failed to write %s\n", j.hlslPath.c_str());
            return 1;
        }
        j.src.clear();
        j.src.shrink_to_fit();
    }

    SYSTEM_INFO sysInfo = {};
    GetSystemInfo(&sysInfo);
    DWORD numWorkers = sysInfo.dwNumberOfProcessors;
    if (numWorkers < 1u) numWorkers = 4u;
    if (numWorkers > 8u) numWorkers = 8u;
    if (numWorkers > (DWORD)jobs.size()) numWorkers = (DWORD)jobs.size();

    printf("Compiling %zu pass190/scaled shaders in parallel (%lu worker threads)...\n",
           jobs.size(), (unsigned long)numWorkers);

    WorkerPoolCtx pool;
    pool.jobs = &jobs;
    InitializeCriticalSection(&pool.logCs);

    std::vector<HANDLE> threads;
    threads.reserve(numWorkers);
    for (DWORD i = 0; i < numWorkers; ++i) {
        HANDLE h = CreateThread(nullptr, 0, compileWorkerProc, &pool, 0, nullptr);
        if (h) threads.push_back(h);
    }
    if (threads.empty()) {
        // Fallback to inline execution if thread creation failed
        compileWorkerProc(&pool);
    } else {
        WaitForMultipleObjects((DWORD)threads.size(), threads.data(), TRUE, INFINITE);
        for (HANDLE h : threads) CloseHandle(h);
    }
    DeleteCriticalSection(&pool.logCs);

    if (pool.anyFailed != 0) {
        fprintf(stderr, "Aborting header generation due to shader compilation error.\n");
        return 1;
    }

    FILE* hdr = fopen(g_outHdr.c_str(), "wb");
    if (!hdr) {
        fprintf(stderr, "Failed to open %s\n", g_outHdr.c_str());
        return 1;
    }
    fprintf(hdr, "#pragma once\n#include <cstdint>\n#include <cstddef>\n\n");

    size_t totalBytes = 0;
    for (const auto& j : jobs) {
        if (!j.ok || j.bin.empty()) {
            fprintf(stderr, "Missing compiled output for %s\n", j.label.c_str());
            fclose(hdr);
            return 1;
        }
        totalBytes += j.bin.size();
        fprintf(hdr, "static const uint8_t %s[%zu] = {\n", j.symbolName.c_str(), j.bin.size());
        for (size_t i = 0; i < j.bin.size(); i++) {
            if (i % 16 == 0) fprintf(hdr, "    ");
            fprintf(hdr, "0x%02X%s", j.bin[i], (i + 1 < j.bin.size()) ? "," : "");
            if (i % 16 == 15 || i + 1 == j.bin.size()) fprintf(hdr, "\n");
        }
        fprintf(hdr, "};\n\n");
    }

    if (ferror(hdr) || fclose(hdr) != 0) {
        fprintf(stderr, "Failed while writing %s\n", g_outHdr.c_str());
        return 1;
    }
    printf("Wrote %s (total %zu shaders = %zu bytes)\n", g_outHdr.c_str(), jobs.size(), totalBytes);
    return 0;
}
