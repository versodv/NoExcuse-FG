// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
// Build-time generator for the SM 6.0 FSR 3.1 Multi-Frame Generation (2x-6x & Adaptive 1.0x-6.0x)
// fused compute shader. Compiles original HLSL with DXC 1.8.2502.8 to cs_6_0 (zero WMMA/DP4a/FP8,
// runs on Polaris RX 400/500, Vega, RDNA 1 RX 5000, GTX 900/1000/1600, Intel UHD/Iris Xe, and newer).
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const char kFsr31MfgMultiHlsl[] = R"HLSL(
// Original SM 6.0 Fused Multi-t Synthesis Shader for FSR 3.1.6 MFG Fallback
// Reads AMD FSR 3.1.6's precomputed Game MV field, Optical Flow MV field, Disocclusion mask,
// Inpainting pyramid, SCD state, and Prev/Curr color buffers to synthesize 1..6 continuous-t
// interpolated frames in a single compute dispatch (ZERO CopyResource, ZERO Typed UAV Load).

cbuffer cbFI : register(b0) {
    int2   renderSize;
    int2   displaySize;
    float2 displaySizeRcp;
    float  cameraNear;
    float  cameraFar;
    int2   colorRectSize;
    int    Mode;
    int    reset;
    float4 fDeviceToViewDepth;
    float  deltaTime;
    int    HUDLessAttachedFactor;
    int2   distortionFieldSize;
    float2 opticalFlowScale;
    int    opticalFlowBlockSize;
    uint   dispatchFlags;
    int2   maxRenderSize;
    int    opticalFlowHalfResMode;
    int    NumInstances;
    int2   interpolationRectBase;
    int2   interpolationRectSize;
    float3 debugBarColor;
    uint   backBufferTransferFunction;
    float2 minMaxLuminance;
    float  fTanHalfFOV;
    int    _pad1;
    float2 fJitter;
    float2 fMotionVectorScale;
    int2   colorRectBase;
    int2   _pad2;
};

cbuffer cbMulti : register(b1) {
    uint  multiFlags;   // bit 0 = writeHudRaw (u6), bit 1 = forceNoHudless
    uint  synthCnt;     // 1..6
    float t0;
    float t1;
    float t2;
    float t3;
    float t4;
    float t5;
};

SamplerState s_LinearClamp : register(s0);

Texture2D<uint>   r_game_mv_x        : register(t0);
Texture2D<uint>   r_game_mv_y        : register(t1);
Texture2D<uint>   r_of_mv_x          : register(t2);
Texture2D<uint>   r_of_mv_y          : register(t3);
Texture2D<float4> r_prev_color       : register(t4);
Texture2D<float4> r_curr_color       : register(t5);
Texture2D<float4> r_disocclusion     : register(t6);
Texture2D<float4> r_inpaint_pyramid  : register(t7);
Texture2D<uint>   r_optical_flow_scd : register(t8);
Texture2D<float4> r_present_bb       : register(t9);

RWTexture2D<float4> rw_out0          : register(u0);
RWTexture2D<float4> rw_out1          : register(u1);
RWTexture2D<float4> rw_out2          : register(u2);
RWTexture2D<float4> rw_out3          : register(u3);
RWTexture2D<float4> rw_out4          : register(u4);
RWTexture2D<float4> rw_out5          : register(u5);
RWTexture2D<float4> rw_hud_raw       : register(u6);

float2 unpackFieldMv(uint pxX, uint pxY, out float prio, out bool valid) {
    valid = (pxX != 0u || pxY != 0u);
    prio  = float((pxX >> 21u) & 1023u) * (1.0f / 1023.0f);
    if (!valid) return float2(0.0f, 0.0f);
    float mx = f16tof32(pxX & 0xFFFFu);
    float my = f16tof32(pxY & 0xFFFFu);
    if (!isfinite(mx) || !isfinite(my) || abs(mx) > 2.0f || abs(my) > 2.0f) {
        valid = false;
        prio  = 0.0f;
        return float2(0.0f, 0.0f);
    }
    return float2(mx, my);
}

float2 sampleCombinedMv(float2 uv, uint2 gmDim, uint2 ofDim, out bool anyValid, out float gamePrio) {
    int2 maxG = int2(gmDim) - int2(1, 1);
    int2 gCoord = clamp(int2(uv * float2(gmDim)), int2(0, 0), maxG);
    bool gValid = false;
    float gPrio = 0.0f;
    float2 gMv = unpackFieldMv(
        r_game_mv_x.Load(int3(gCoord, 0)),
        r_game_mv_y.Load(int3(gCoord, 0)),
        gPrio, gValid);

    // Fill sparse forward-splat holes in r_game_motion_vector_field via tiny neighborhood search
    // (avoids zero-MV streaks between moving object silhouettes without needing an extra pyramid pass).
    if (!gValid) {
        static const int2 kOffsets[8] = {
            int2( 1,  0), int2(-1,  0), int2( 0,  1), int2( 0, -1),
            int2( 2,  2), int2(-2,  2), int2( 2, -2), int2(-2, -2)
        };
        float bestPrio = -1.0f;
        [unroll] for (int i = 0; i < 8; ++i) {
            int2 nc = clamp(gCoord + kOffsets[i], int2(0, 0), maxG);
            bool nv = false;
            float np = 0.0f;
            float2 nmv = unpackFieldMv(
                r_game_mv_x.Load(int3(nc, 0)),
                r_game_mv_y.Load(int3(nc, 0)),
                np, nv);
            if (nv && np > bestPrio) {
                bestPrio = np;
                gMv = nmv;
                gPrio = np;
                gValid = true;
            }
        }
    }

    int2 oCoord = clamp(int2(uv * float2(ofDim)), int2(0, 0), int2(ofDim) - int2(1, 1));
    bool oValid = false;
    float oPrio = 0.0f;
    float2 oMv = unpackFieldMv(
        r_of_mv_x.Load(int3(oCoord, 0)),
        r_of_mv_y.Load(int3(oCoord, 0)),
        oPrio, oValid);

    gamePrio = gPrio;
    if (gValid && oValid) {
        float gLen = dot(gMv, gMv);
        float oLen = dot(oMv, oMv);
        anyValid = true;
        if (gLen < 1e-8f && oLen > 1e-6f && oPrio > 0.25f) {
            return oMv;
        }
        return gMv;
    }
    if (gValid) { anyValid = true; return gMv; }
    if (oValid) { anyValid = true; return oMv; }
    anyValid = false;
    return float2(0.0f, 0.0f);
}

float3 sampleInpaintFallback(float2 uv, float3 fallbackCol) {
    // Walk coarse mips of AMD's precomputed InpaintingPyramid (same progressive fill as FSR 3.1 Inpainting)
    float4 inp = r_inpaint_pyramid.SampleLevel(s_LinearClamp, uv, 0.0f);
    if (inp.a > 0.15f) return inp.rgb / max(inp.a, 1e-4f);
    inp = r_inpaint_pyramid.SampleLevel(s_LinearClamp, uv, 2.0f);
    if (inp.a > 0.05f) return inp.rgb / max(inp.a, 1e-4f);
    inp = r_inpaint_pyramid.SampleLevel(s_LinearClamp, uv, 4.0f);
    if (inp.a > 0.01f) return inp.rgb / max(inp.a, 1e-4f);
    return fallbackCol;
}

float3 toPerceptual3(float3 c) {
    float3 x = max(c, 0.0f);
    return (backBufferTransferFunction == 2u) ? (x * rcp(1.0f + x)) : x;
}

void writeOutSlot(uint idx, uint2 px, float4 val, bool writeHudRaw) {
    if (idx == 0u) {
        rw_out0[px] = val;
        if (writeHudRaw) rw_hud_raw[px] = val;
    } else if (idx == 1u) {
        rw_out1[px] = val;
    } else if (idx == 2u) {
        rw_out2[px] = val;
    } else if (idx == 3u) {
        rw_out3[px] = val;
    } else if (idx == 4u) {
        rw_out4[px] = val;
    } else if (idx == 5u) {
        rw_out5[px] = val;
    }
}

[numthreads(8, 8, 1)]
void main(uint3 dtid : SV_DispatchThreadID) {
    uint2 px = dtid.xy;
    if (px.x >= (uint)displaySize.x || px.y >= (uint)displaySize.y) return;

    const bool writeHudRaw    = ((multiFlags & 1u) != 0u);
    const bool forceNoHudless = ((multiFlags & 2u) != 0u);
    const uint cnt            = min(synthCnt, 6u);
    if (cnt == 0u) return;

    int2 rectBase = interpolationRectBase;
    int2 rectSize = interpolationRectSize;
    if (rectSize.x <= 0 || rectSize.y <= 0) {
        rectBase = int2(0, 0);
        rectSize = displaySize;
    }

    int2 relPx = int2(px) - rectBase;
    const bool inRect = (relPx.x >= 0 && relPx.y >= 0 && relPx.x < rectSize.x && relPx.y < rectSize.y);

    float4 currDirect = (HUDLessAttachedFactor == 0 || forceNoHudless)
        ? r_present_bb.Load(int3(px, 0))
        : r_curr_color.Load(int3(px, 0));

    if (!inRect || reset != 0) {
        [loop] for (uint k = 0u; k < cnt; ++k) {
            writeOutSlot(k, px, float4(currDirect.rgb, 1.0f), writeHudRaw);
        }
        return;
    }

    uint2 gmDim, ofDim;
    r_game_mv_x.GetDimensions(gmDim.x, gmDim.y);
    r_of_mv_x.GetDimensions(ofDim.x, ofDim.y);
    gmDim = max(gmDim, uint2(1u, 1u));
    ofDim = max(ofDim, uint2(1u, 1u));

    float2 uv = (float2(relPx) + 0.5f) / float2(rectSize);

    // Sample midpoint motion vector field at pixel UV once
    bool baseValid = false;
    float basePrio = 0.0f;
    float2 mvBase = sampleCombinedMv(uv, gmDim, ofDim, baseValid, basePrio);

    // Pre-compute HUD composite mask when HUDLess is attached (exact same role as AMD PSO 15 HUD blend)
    // OR static-UI guard when running without HUDLess.
    float3 prevDirectRgb = r_prev_color.Load(int3(px, 0)).rgb;
    float3 currColorRgb  = r_curr_color.Load(int3(px, 0)).rgb;
    float3 presentBbRgb  = r_present_bb.Load(int3(px, 0)).rgb;
    float hudOverlayAlpha = 0.0f;
    if (HUDLessAttachedFactor != 0 && !forceNoHudless) {
        float3 dHud = abs(presentBbRgb - currColorRgb);
        float maxHudD = max(dHud.r, max(dHud.g, dHud.b));
        if (maxHudD > 0.002f) {
            float3 lc = toPerceptual3(currColorRgb);
            float3 lb = toPerceptual3(presentBbRgb);
            float3 mx = max(lc, lb);
            float3 mn = min(lc, lb);
            float3 rt = float3(mx.r > 1e-5f ? mn.r / mx.r : 0.0f,
                               mx.g > 1e-5f ? mn.g / mx.g : 0.0f,
                               mx.b > 1e-5f ? mn.b / mx.b : 0.0f);
            float3 rel = saturate((1.0f - rt) * 10.0f);
            hudOverlayAlpha = max(rel.r, max(rel.g, rel.b));
        }
    } else {
        float3 dStatic = abs(toPerceptual3(currColorRgb) - toPerceptual3(prevDirectRgb));
        float maxD = max(dStatic.r, max(dStatic.g, dStatic.b));
        float mvPxLen = length(mvBase * 2.0f * float2(rectSize));
        if (maxD < 0.008f && mvPxLen > 2.5f) {
            hudOverlayAlpha = saturate((0.008f - maxD) * 200.0f);
        }
    }

    float tArr[6] = { t0, t1, t2, t3, t4, t5 };

    [loop] for (uint k = 0u; k < cnt; ++k) {
        float t = clamp(tArr[k], 0.01f, 0.99f);

        // 1-step midpoint coordinate refinement: FSR 3.1's vector fields store HALF-FRAME MVs (mvHalf = 0.5 * fullMv)
        // splatted at t = 0.5, where Prev = uv + mvHalf and Curr = uv - mvHalf (fullMv = uv_prev - uv_curr = 2.0 * mvHalf).
        // An object located at `uv` at time `t` was at `uvMid = uv + fullMv * (t - 0.5)` at t = 0.5.
        float2 fullMvBase = mvBase * 2.0f;
        float2 uvMid = saturate(uv + fullMvBase * (t - 0.5f));
        bool midValid = false;
        float midPrio = 0.0f;
        float2 mvMid = sampleCombinedMv(uvMid, gmDim, ofDim, midValid, midPrio);
        float2 fullMv = midValid ? (mvMid * 2.0f) : fullMvBase;
        if (!midValid) {
            midValid = baseValid;
        }

        // Bidirectional warp coordinates:
        // fullMv = uv_prev - uv_curr  =>  uvPrev(t) = uv + fullMv * t,  uvCurr(t) = uv - fullMv * (1 - t)
        float2 uvPrevRaw = uv + fullMv * t;
        float2 uvCurrRaw = uv - fullMv * (1.0f - t);

        bool prevInBounds = (uvPrevRaw.x >= 0.0f && uvPrevRaw.x <= 1.0f && uvPrevRaw.y >= 0.0f && uvPrevRaw.y <= 1.0f);
        bool currInBounds = (uvCurrRaw.x >= 0.0f && uvCurrRaw.x <= 1.0f && uvCurrRaw.y >= 0.0f && uvCurrRaw.y <= 1.0f);

        float2 uvPrev = saturate(uvPrevRaw);
        float2 uvCurr = saturate(uvCurrRaw);

        float3 colPrev = r_prev_color.SampleLevel(s_LinearClamp, uvPrev, 0.0f).rgb;
        float3 colCurr = r_curr_color.SampleLevel(s_LinearClamp, uvCurr, 0.0f).rgb;

        // AMD FSR 3.1 r_disocclusion_mask (R8G8_UNORM): .x = prev visibility [0=occluded..1=visible], .y = curr visibility
        float2 dis = r_disocclusion.SampleLevel(s_LinearClamp, uvMid, 0.0f).xy;
        float visPrev = prevInBounds ? saturate(dis.x) : 0.0f;
        float visCurr = currInBounds ? saturate(dis.y) : 0.0f;

        float wPrev = (1.0f - t) * visPrev;
        float wCurr = t * visCurr;
        float wSum  = wPrev + wCurr;

        float3 outRgb;
        if (wSum > 0.05f) {
            outRgb = (colPrev * wPrev + colCurr * wCurr) / wSum;
            // Mild bilateral consistency clamp when both directions are visible to prevent double-edge ghosting
            if (visPrev > 0.5f && visCurr > 0.5f && !midValid) {
                float3 directBlend = lerp(prevDirectRgb, currColorRgb, t);
                outRgb = lerp(directBlend, outRgb, 0.5f);
            }
        } else {
            // Both directions disoccluded or out-of-bounds: pull from AMD's precomputed InpaintingPyramid
            float3 fallbackBlend = prevInBounds ? colPrev : (currInBounds ? colCurr : currColorRgb);
            outRgb = sampleInpaintFallback(uv, fallbackBlend);
        }

        if (hudOverlayAlpha > 0.0f) {
            outRgb = lerp(outRgb, presentBbRgb, hudOverlayAlpha);
        }

        // Guard against NaN/Inf
        if (!isfinite(outRgb.r) || !isfinite(outRgb.g) || !isfinite(outRgb.b)) {
            outRgb = currDirect.rgb;
        }

        writeOutSlot(k, px, float4(outRgb, 1.0f), writeHudRaw);
    }
}
)HLSL";

static bool runDxc(const std::string& dxcPath, const std::string& hlslPath, const std::string& outBin) {
    std::string cmd = "\"" + dxcPath + "\" -T cs_6_0 -E main -O3 -Fo \"" + outBin + "\" \"" + hlslPath + "\"";
    STARTUPINFOA si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::vector<char> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back('\0');
    if (!CreateProcessA(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        fprintf(stderr, "gen_fsr31_mfg: CreateProcess failed err=%lu\n", GetLastError());
        return false;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD exitCode = 1;
    GetExitCodeProcess(pi.hProcess, &exitCode);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (exitCode == 0);
}

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: gen_fsr31_mfg <dxc.exe> <work_dir> <out_header.h>\n");
        return 1;
    }
    std::string dxcPath = argv[1];
    std::string workDir = argv[2];
    std::string outHdr  = argv[3];

    CreateDirectoryA(workDir.c_str(), nullptr);
    std::string hlslPath = workDir + "\\fsr31_mfg_multi.hlsl";
    std::string dxilPath = workDir + "\\fsr31_mfg_multi.dxil";

    FILE* hf = fopen(hlslPath.c_str(), "wb");
    if (!hf) {
        fprintf(stderr, "gen_fsr31_mfg: failed to write %s\n", hlslPath.c_str());
        return 1;
    }
    fwrite(kFsr31MfgMultiHlsl, 1, sizeof(kFsr31MfgMultiHlsl) - 1, hf);
    fclose(hf);

    if (!runDxc(dxcPath, hlslPath, dxilPath)) {
        fprintf(stderr, "gen_fsr31_mfg: DXC cs_6_0 compilation failed!\n");
        return 1;
    }

    FILE* bf = fopen(dxilPath.c_str(), "rb");
    if (!bf) {
        fprintf(stderr, "gen_fsr31_mfg: failed to open %s\n", dxilPath.c_str());
        return 1;
    }
    fseek(bf, 0, SEEK_END);
    long sz = ftell(bf);
    fseek(bf, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(bf);
        fprintf(stderr, "gen_fsr31_mfg: empty DXIL output\n");
        return 1;
    }
    std::vector<uint8_t> bin((size_t)sz);
    fread(bin.data(), 1, (size_t)sz, bf);
    fclose(bf);

    FILE* of = fopen(outHdr.c_str(), "wb");
    if (!of) {
        fprintf(stderr, "gen_fsr31_mfg: failed to write %s\n", outHdr.c_str());
        return 1;
    }
    fprintf(of, "// Auto-generated by tools/gen_fsr31_mfg.cpp (SM 6.0 cs_6_0, DXC 1.8.2502.8)\n");
    fprintf(of, "#pragma once\n#include <cstdint>\n#include <cstddef>\n\n");
    fprintf(of, "static constexpr size_t kFsr31MfgMultiDxilSize = %zu;\n", bin.size());
    fprintf(of, "alignas(4) static const uint8_t kFsr31MfgMultiDxil[%zu] = {\n", bin.size());
    for (size_t i = 0; i < bin.size(); ++i) {
        if ((i % 16) == 0) fprintf(of, "    ");
        fprintf(of, "0x%02X%s", bin[i], (i + 1 < bin.size()) ? "," : "");
        if ((i % 16) == 15 || i + 1 == bin.size()) fprintf(of, "\n");
    }
    fprintf(of, "};\n");
    fclose(of);

    printf("[gen_fsr31_mfg] Generated %s (%zu B, SM 6.0 cs_6_0)\n", outHdr.c_str(), bin.size());
    return 0;
}
