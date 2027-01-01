// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

namespace {

// Upgrades all 78 decompiled RDNA 2 WMMA shaders (including Stage-2 even FP8-island passes 158..184)
// from 72 ds_bpermute/WMMA -> 4 ds_bpermute/WMMA + native dot2add + [WaveSize(32)]:
// - SwmLoadA_Init(byteOff, stride, lane) returns (byteOff, stride, 0u) without loading or bpermuting A!
// - SwmMulAccum directly loads A rows (mBase + 0..7) via 16-byte Load4 (half-wave uniform L0 broadcast, ZERO bpermute!)
// - B only exchanges its opposite half via ONE 4-dword WaveReadLaneAt(mine, wbase + (lane ^ 16u)) (4 bpermutes instead of 8!)
// - 4-row-interleaved dot2add (v_dot2_f32_f16) hides 4-cycle ALU latency with FP32 accumulation!

static const char* kOldLoadA = R"HLSL(SWM SwmLoadA_Init(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 16u;
    uint4 v = InitializerBuffer.Load4(addr);
    return SwmMake(v.x, v.y, v.z, v.w, 0u, 0u, 0u, 0u);
})HLSL";

static const char* kNewLoadA = R"HLSL(SWM SwmLoadA_Init(uint byteOff, uint stride, uint lane) {
    return SwmMake(byteOff, stride, 0u, 0u, 0u, 0u, 0u, 0u);
})HLSL";

static const char* kOldLoadAScr = R"HLSL(SWM SwmLoadA_Scr(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 16u;
    uint4 v = ScratchBuffer.Load4(addr);
    return SwmMake(v.x, v.y, v.z, v.w, 0u, 0u, 0u, 0u);
})HLSL";

static const char* kNewLoadAScr = R"HLSL(SWM SwmLoadA_Scr(uint byteOff, uint stride, uint lane) {
    return SwmMake(byteOff, stride, 1u, 0u, 0u, 0u, 0u, 0u);
})HLSL";

static const char* kOldDotAndMulStart = "float SwmDot16H2(uint4 aLo, uint4 aHi,";
static const char* kOldMulEnd = "#endif\n}";

static const char* kNewDotAndMulInitOnly = R"HLSL(void SwmDot4Rows(uint w0, uint w1, uint w2, uint w3,
                 float16_t2 b0, float16_t2 b1, float16_t2 b2, float16_t2 b3,
                 float16_t2 b4, float16_t2 b5, float16_t2 b6, float16_t2 b7,
                 inout float c0, inout float c1, inout float c2, inout float c3) {
    uint4 a0L = InitializerBuffer.Load4(w0);
    uint4 a1L = InitializerBuffer.Load4(w1);
    uint4 a2L = InitializerBuffer.Load4(w2);
    uint4 a3L = InitializerBuffer.Load4(w3);
    c0 = dot2add(SwmUnpackH2(a0L.x), b0, c0);
    c1 = dot2add(SwmUnpackH2(a1L.x), b0, c1);
    c2 = dot2add(SwmUnpackH2(a2L.x), b0, c2);
    c3 = dot2add(SwmUnpackH2(a3L.x), b0, c3);
    c0 = dot2add(SwmUnpackH2(a0L.y), b1, c0);
    c1 = dot2add(SwmUnpackH2(a1L.y), b1, c1);
    c2 = dot2add(SwmUnpackH2(a2L.y), b1, c2);
    c3 = dot2add(SwmUnpackH2(a3L.y), b1, c3);
    c0 = dot2add(SwmUnpackH2(a0L.z), b2, c0);
    c1 = dot2add(SwmUnpackH2(a1L.z), b2, c1);
    c2 = dot2add(SwmUnpackH2(a2L.z), b2, c2);
    c3 = dot2add(SwmUnpackH2(a3L.z), b2, c3);
    c0 = dot2add(SwmUnpackH2(a0L.w), b3, c0);
    c1 = dot2add(SwmUnpackH2(a1L.w), b3, c1);
    c2 = dot2add(SwmUnpackH2(a2L.w), b3, c2);
    c3 = dot2add(SwmUnpackH2(a3L.w), b3, c3);

    uint4 a0H = InitializerBuffer.Load4(w0 + 16u);
    uint4 a1H = InitializerBuffer.Load4(w1 + 16u);
    uint4 a2H = InitializerBuffer.Load4(w2 + 16u);
    uint4 a3H = InitializerBuffer.Load4(w3 + 16u);
    c0 = dot2add(SwmUnpackH2(a0H.x), b4, c0);
    c1 = dot2add(SwmUnpackH2(a1H.x), b4, c1);
    c2 = dot2add(SwmUnpackH2(a2H.x), b4, c2);
    c3 = dot2add(SwmUnpackH2(a3H.x), b4, c3);
    c0 = dot2add(SwmUnpackH2(a0H.y), b5, c0);
    c1 = dot2add(SwmUnpackH2(a1H.y), b5, c1);
    c2 = dot2add(SwmUnpackH2(a2H.y), b5, c2);
    c3 = dot2add(SwmUnpackH2(a3H.y), b5, c3);
    c0 = dot2add(SwmUnpackH2(a0H.z), b6, c0);
    c1 = dot2add(SwmUnpackH2(a1H.z), b6, c1);
    c2 = dot2add(SwmUnpackH2(a2H.z), b6, c2);
    c3 = dot2add(SwmUnpackH2(a3H.z), b6, c3);
    c0 = dot2add(SwmUnpackH2(a0H.w), b7, c0);
    c1 = dot2add(SwmUnpackH2(a1H.w), b7, c1);
    c2 = dot2add(SwmUnpackH2(a2H.w), b7, c2);
    c3 = dot2add(SwmUnpackH2(a3H.w), b7, c3);
}

SWM SwmMulAccum(SWM aM, SWM bM, SWM c, uint lane, uint wbase) {
    uint mBase = (lane >> 4u) * 8u;
    uint wBase = aM.r0 + mBase * aM.r1;
    uint wStr  = aM.r1;
    uint4 mine  = uint4(bM.r0, bM.r1, bM.r2, bM.r3);
    uint4 other = WaveReadLaneAt(mine, wbase + (lane ^ 16u));
    bool isLo   = (lane < 16u);
    uint4 bLo   = isLo ? mine : other;
    uint4 bHi   = isLo ? other : mine;
    float16_t2 b0 = SwmUnpackH2(bLo.x); float16_t2 b1 = SwmUnpackH2(bLo.y);
    float16_t2 b2 = SwmUnpackH2(bLo.z); float16_t2 b3 = SwmUnpackH2(bLo.w);
    float16_t2 b4 = SwmUnpackH2(bHi.x); float16_t2 b5 = SwmUnpackH2(bHi.y);
    float16_t2 b6 = SwmUnpackH2(bHi.z); float16_t2 b7 = SwmUnpackH2(bHi.w);
    float s0 = asfloat(c.r0), s1 = asfloat(c.r1), s2 = asfloat(c.r2), s3 = asfloat(c.r3);
    float s4 = asfloat(c.r4), s5 = asfloat(c.r5), s6 = asfloat(c.r6), s7 = asfloat(c.r7);
    SwmDot4Rows(wBase + 0u * wStr, wBase + 1u * wStr, wBase + 2u * wStr, wBase + 3u * wStr, b0, b1, b2, b3, b4, b5, b6, b7, s0, s1, s2, s3);
    SwmDot4Rows(wBase + 4u * wStr, wBase + 5u * wStr, wBase + 6u * wStr, wBase + 7u * wStr, b0, b1, b2, b3, b4, b5, b6, b7, s4, s5, s6, s7);
    return SwmMake(asuint(s0), asuint(s1), asuint(s2), asuint(s3), asuint(s4), asuint(s5), asuint(s6), asuint(s7));
})HLSL";

static const char* kNewDotAndMulWithScr = R"HLSL(void SwmDot4Rows(uint w0, uint w1, uint w2, uint w3,
                 float16_t2 b0, float16_t2 b1, float16_t2 b2, float16_t2 b3,
                 float16_t2 b4, float16_t2 b5, float16_t2 b6, float16_t2 b7,
                 inout float c0, inout float c1, inout float c2, inout float c3) {
    uint4 a0L = InitializerBuffer.Load4(w0);
    uint4 a1L = InitializerBuffer.Load4(w1);
    uint4 a2L = InitializerBuffer.Load4(w2);
    uint4 a3L = InitializerBuffer.Load4(w3);
    c0 = dot2add(SwmUnpackH2(a0L.x), b0, c0);
    c1 = dot2add(SwmUnpackH2(a1L.x), b0, c1);
    c2 = dot2add(SwmUnpackH2(a2L.x), b0, c2);
    c3 = dot2add(SwmUnpackH2(a3L.x), b0, c3);
    c0 = dot2add(SwmUnpackH2(a0L.y), b1, c0);
    c1 = dot2add(SwmUnpackH2(a1L.y), b1, c1);
    c2 = dot2add(SwmUnpackH2(a2L.y), b1, c2);
    c3 = dot2add(SwmUnpackH2(a3L.y), b1, c3);
    c0 = dot2add(SwmUnpackH2(a0L.z), b2, c0);
    c1 = dot2add(SwmUnpackH2(a1L.z), b2, c1);
    c2 = dot2add(SwmUnpackH2(a2L.z), b2, c2);
    c3 = dot2add(SwmUnpackH2(a3L.z), b2, c3);
    c0 = dot2add(SwmUnpackH2(a0L.w), b3, c0);
    c1 = dot2add(SwmUnpackH2(a1L.w), b3, c1);
    c2 = dot2add(SwmUnpackH2(a2L.w), b3, c2);
    c3 = dot2add(SwmUnpackH2(a3L.w), b3, c3);

    uint4 a0H = InitializerBuffer.Load4(w0 + 16u);
    uint4 a1H = InitializerBuffer.Load4(w1 + 16u);
    uint4 a2H = InitializerBuffer.Load4(w2 + 16u);
    uint4 a3H = InitializerBuffer.Load4(w3 + 16u);
    c0 = dot2add(SwmUnpackH2(a0H.x), b4, c0);
    c1 = dot2add(SwmUnpackH2(a1H.x), b4, c1);
    c2 = dot2add(SwmUnpackH2(a2H.x), b4, c2);
    c3 = dot2add(SwmUnpackH2(a3H.x), b4, c3);
    c0 = dot2add(SwmUnpackH2(a0H.y), b5, c0);
    c1 = dot2add(SwmUnpackH2(a1H.y), b5, c1);
    c2 = dot2add(SwmUnpackH2(a2H.y), b5, c2);
    c3 = dot2add(SwmUnpackH2(a3H.y), b5, c3);
    c0 = dot2add(SwmUnpackH2(a0H.z), b6, c0);
    c1 = dot2add(SwmUnpackH2(a1H.z), b6, c1);
    c2 = dot2add(SwmUnpackH2(a2H.z), b6, c2);
    c3 = dot2add(SwmUnpackH2(a3H.z), b6, c3);
    c0 = dot2add(SwmUnpackH2(a0H.w), b7, c0);
    c1 = dot2add(SwmUnpackH2(a1H.w), b7, c1);
    c2 = dot2add(SwmUnpackH2(a2H.w), b7, c2);
    c3 = dot2add(SwmUnpackH2(a3H.w), b7, c3);
}

void SwmDot4Rows_Scr(uint w0, uint w1, uint w2, uint w3,
                     float16_t2 b0, float16_t2 b1, float16_t2 b2, float16_t2 b3,
                     float16_t2 b4, float16_t2 b5, float16_t2 b6, float16_t2 b7,
                     inout float c0, inout float c1, inout float c2, inout float c3) {
    uint4 a0L = ScratchBuffer.Load4(w0);
    uint4 a1L = ScratchBuffer.Load4(w1);
    uint4 a2L = ScratchBuffer.Load4(w2);
    uint4 a3L = ScratchBuffer.Load4(w3);
    c0 = dot2add(SwmUnpackH2(a0L.x), b0, c0);
    c1 = dot2add(SwmUnpackH2(a1L.x), b0, c1);
    c2 = dot2add(SwmUnpackH2(a2L.x), b0, c2);
    c3 = dot2add(SwmUnpackH2(a3L.x), b0, c3);
    c0 = dot2add(SwmUnpackH2(a0L.y), b1, c0);
    c1 = dot2add(SwmUnpackH2(a1L.y), b1, c1);
    c2 = dot2add(SwmUnpackH2(a2L.y), b1, c2);
    c3 = dot2add(SwmUnpackH2(a3L.y), b1, c3);
    c0 = dot2add(SwmUnpackH2(a0L.z), b2, c0);
    c1 = dot2add(SwmUnpackH2(a1L.z), b2, c1);
    c2 = dot2add(SwmUnpackH2(a2L.z), b2, c2);
    c3 = dot2add(SwmUnpackH2(a3L.z), b2, c3);
    c0 = dot2add(SwmUnpackH2(a0L.w), b3, c0);
    c1 = dot2add(SwmUnpackH2(a1L.w), b3, c1);
    c2 = dot2add(SwmUnpackH2(a2L.w), b3, c2);
    c3 = dot2add(SwmUnpackH2(a3L.w), b3, c3);

    uint4 a0H = ScratchBuffer.Load4(w0 + 16u);
    uint4 a1H = ScratchBuffer.Load4(w1 + 16u);
    uint4 a2H = ScratchBuffer.Load4(w2 + 16u);
    uint4 a3H = ScratchBuffer.Load4(w3 + 16u);
    c0 = dot2add(SwmUnpackH2(a0H.x), b4, c0);
    c1 = dot2add(SwmUnpackH2(a1H.x), b4, c1);
    c2 = dot2add(SwmUnpackH2(a2H.x), b4, c2);
    c3 = dot2add(SwmUnpackH2(a3H.x), b4, c3);
    c0 = dot2add(SwmUnpackH2(a0H.y), b5, c0);
    c1 = dot2add(SwmUnpackH2(a1H.y), b5, c1);
    c2 = dot2add(SwmUnpackH2(a2H.y), b5, c2);
    c3 = dot2add(SwmUnpackH2(a3H.y), b5, c3);
    c0 = dot2add(SwmUnpackH2(a0H.z), b6, c0);
    c1 = dot2add(SwmUnpackH2(a1H.z), b6, c1);
    c2 = dot2add(SwmUnpackH2(a2H.z), b6, c2);
    c3 = dot2add(SwmUnpackH2(a3H.z), b6, c3);
    c0 = dot2add(SwmUnpackH2(a0H.w), b7, c0);
    c1 = dot2add(SwmUnpackH2(a1H.w), b7, c1);
    c2 = dot2add(SwmUnpackH2(a2H.w), b7, c2);
    c3 = dot2add(SwmUnpackH2(a3H.w), b7, c3);
}

SWM SwmMulAccum(SWM aM, SWM bM, SWM c, uint lane, uint wbase) {
    uint mBase = (lane >> 4u) * 8u;
    uint wBase = aM.r0 + mBase * aM.r1;
    uint wStr  = aM.r1;
    uint4 mine  = uint4(bM.r0, bM.r1, bM.r2, bM.r3);
    uint4 other = WaveReadLaneAt(mine, wbase + (lane ^ 16u));
    bool isLo   = (lane < 16u);
    uint4 bLo   = isLo ? mine : other;
    uint4 bHi   = isLo ? other : mine;
    float16_t2 b0 = SwmUnpackH2(bLo.x); float16_t2 b1 = SwmUnpackH2(bLo.y);
    float16_t2 b2 = SwmUnpackH2(bLo.z); float16_t2 b3 = SwmUnpackH2(bLo.w);
    float16_t2 b4 = SwmUnpackH2(bHi.x); float16_t2 b5 = SwmUnpackH2(bHi.y);
    float16_t2 b6 = SwmUnpackH2(bHi.z); float16_t2 b7 = SwmUnpackH2(bHi.w);
    float s0 = asfloat(c.r0), s1 = asfloat(c.r1), s2 = asfloat(c.r2), s3 = asfloat(c.r3);
    float s4 = asfloat(c.r4), s5 = asfloat(c.r5), s6 = asfloat(c.r6), s7 = asfloat(c.r7);
    if (aM.r2 != 0u) {
        SwmDot4Rows_Scr(wBase + 0u * wStr, wBase + 1u * wStr, wBase + 2u * wStr, wBase + 3u * wStr, b0, b1, b2, b3, b4, b5, b6, b7, s0, s1, s2, s3);
        SwmDot4Rows_Scr(wBase + 4u * wStr, wBase + 5u * wStr, wBase + 6u * wStr, wBase + 7u * wStr, b0, b1, b2, b3, b4, b5, b6, b7, s4, s5, s6, s7);
    } else {
        SwmDot4Rows(wBase + 0u * wStr, wBase + 1u * wStr, wBase + 2u * wStr, wBase + 3u * wStr, b0, b1, b2, b3, b4, b5, b6, b7, s0, s1, s2, s3);
        SwmDot4Rows(wBase + 4u * wStr, wBase + 5u * wStr, wBase + 6u * wStr, wBase + 7u * wStr, b0, b1, b2, b3, b4, b5, b6, b7, s4, s5, s6, s7);
    }
    return SwmMake(asuint(s0), asuint(s1), asuint(s2), asuint(s3), asuint(s4), asuint(s5), asuint(s6), asuint(s7));
})HLSL";

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <rdna2_raw_dir> <rdna2_out_dir>\n", argv[0]);
        return 1;
    }
    std::string bakDir = argv[1];
    std::string outDir = argv[2];
    if (!bakDir.empty() && bakDir.back() != '\\' && bakDir.back() != '/') bakDir.push_back('/');
    if (!outDir.empty() && outDir.back() != '\\' && outDir.back() != '/') outDir.push_back('/');

    // Covers ALL 78 WMMA passes emitted by transpile_rdna2_swm (including Stage-2 even island passes 158..184!)
    static const int kDecompPasses[] = {
        2,4,6,8,10,12,14,16,20,22,24,26,29,32,35,38,41,44,47,50,52,57,59,61,
        63,65,67,69,71,73,75,77,79,81,86,88,90,92,94,96,98,100,102,104,106,108,
        110,115,117,119,121,124,127,130,133,136,139,142,145,147,154,156,158,160,
        162,164,166,168,170,172,174,176,178,180,182,184,186,188
    };

    int ok = 0;
    int scrUsedCnt = 0;
    for (int pn : kDecompPasses) {
        std::string fname = "mlfi_4k_pass" + std::to_string(pn) + "_rdna2.hlsl";
        std::ifstream f(bakDir + fname, std::ios::binary);
        if (!f) { fprintf(stderr, "Missing %s\n", (bakDir + fname).c_str()); return 1; }
        std::string s((std::istreambuf_iterator<char>(f)), {});

        // Normalize CRLF -> LF for matching
        std::string norm;
        norm.reserve(s.size());
        for (char c : s) if (c != '\r') norm.push_back(c);

        if (norm.find("void SwmDot4Rows(") == std::string::npos) {
            size_t fnPos = norm.find("void mlfi_4k_pass");
            bool usesLoadAScr = (fnPos != std::string::npos) &&
                                (norm.find("SwmLoadA_Scr(", fnPos) != std::string::npos);

            size_t p1 = norm.find(kOldLoadA);
            if (p1 == std::string::npos) {
                fprintf(stderr, "SwmLoadA_Init not found in pass%d\n", pn);
                return 1;
            }
            norm.replace(p1, strlen(kOldLoadA), kNewLoadA);

            if (usesLoadAScr) {
                size_t pScr = norm.find(kOldLoadAScr);
                if (pScr == std::string::npos) {
                    fprintf(stderr, "SwmLoadA_Scr not found in pass%d\n", pn);
                    return 1;
                }
                norm.replace(pScr, strlen(kOldLoadAScr), kNewLoadAScr);
                scrUsedCnt++;
            }

            size_t p2 = norm.find(kOldDotAndMulStart);
            size_t p3 = norm.find(kOldMulEnd, p2);
            if (p2 == std::string::npos || p3 == std::string::npos) {
                fprintf(stderr, "SwmMulAccum not found in pass%d\n", pn);
                return 1;
            }
            norm.replace(p2, (p3 + strlen(kOldMulEnd)) - p2,
                         usesLoadAScr ? kNewDotAndMulWithScr : kNewDotAndMulInitOnly);
        }

        // Enforce Wave32 on all decompiled shaders so 32-lane SWM never degrades to half-empty Wave64
        size_t pNt = norm.find("[numthreads(");
        if (pNt != std::string::npos && norm.find("[WaveSize(32)]") == std::string::npos) {
            norm.insert(pNt, "[WaveSize(32)]\n");
        }

        std::ofstream of(outDir + fname, std::ios::binary);
        if (!of) {
            fprintf(stderr, "Failed to open output %s\n", (outDir + fname).c_str());
            return 1;
        }
        of.write(norm.data(), norm.size());
        if (!of.good()) {
            fprintf(stderr, "Failed to write %s\n", (outDir + fname).c_str());
            return 1;
        }
        ok++;
    }
    printf("Patched %d decompiled RDNA 2 shaders with Zero-A-bpermute dot2add + [WaveSize(32)] (Scr-A=%d)!\n", ok, scrUsedCnt);
    return 0;
}
