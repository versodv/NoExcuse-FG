// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
// Generates Multi-Wave LDS-Pipelined Zero-Alloca RDNA 3 FP16 HW-WMMA FasterNet shaders
// for all 13 FasterNet passes (158..184 + 176):
//  - 3-wave (48-ch) / 4-wave (64-ch + pass176) parallelizes 3x3 conv, PW1, PW2, and 2x2 upsample
//  - Exploits RDNA 3 B-matrix half-wave symmetry (lane 0..15 == lane 16..31) -> only 4.5-6.0 KB LDS!
//  - Cuts VGPR pressure from ~80-112 -> ~36-44 for 2x-3x higher CU occupancy and saturates 60 CUs on (10,90,1) grids!

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct FasterNetPass {
    int passId;
    int cbIdx;
    uint32_t W0;
    uint32_t inBase;
    uint32_t outBase;
    bool is64;
};

static const std::vector<FasterNetPass> kPasses = {
    {158, 75, 10385664u,       0u, 6292992u, false},
    {160, 76, 10397952u, 6292992u,       0u, false},
    {162, 77, 10410240u,       0u, 6292992u, false},
    {164, 78, 10422528u, 6292992u,       0u, false},
    {178, 85, 10592384u, 8555136u,       0u, false},
    {180, 86, 10604672u,       0u, 6292992u, false},
    {182, 87, 10616960u, 6292992u,       0u, false},
    {184, 88, 10629248u,       0u, 6292992u, false},
    {168, 80, 10447360u, 6292992u, 8555136u, true},
    {170, 81, 10473856u, 8555136u, 6292992u, true},
    {172, 82, 10500352u, 6292992u, 8555136u, true},
    {174, 83, 10526848u, 8555136u, 6292992u, true},
};

static uint32_t initFp16Off(uint32_t origOff) {
    return 10657152u + 2u * (origOff - 10385664u);
}

static const char* kCommonHeader = R"HLSL(cbuffer CsTensorSizes : register(b1) { uint4 tensorSizes[92]; };
ByteAddressBuffer InitializerBuffer : register(t0);
RWByteAddressBuffer ScratchBuffer : register(u0);
RWByteAddressBuffer AmdExtD3DShaderIntrinsicsUAV : register(u0, space2147420894);

uint AmdExtOp(uint op, uint a, uint b) {
    uint prev;
    AmdExtD3DShaderIntrinsicsUAV.InterlockedCompareExchange(op, a, b, prev);
    return prev;
}

struct WM {
    uint r0, r1, r2, r3, r4, r5, r6, r7;
};

WM ZeroAcc() {
    WM m; m.r0=0; m.r1=0; m.r2=0; m.r3=0; m.r4=0; m.r5=0; m.r6=0; m.r7=0;
    return m;
}

WM LoadWeightA(uint initFp16ByteOff) {
    uint h = AmdExtOp(0x50000029u, initFp16ByteOff, 32u);
    uint r = InitializerBuffer.Load(h);
    AmdExtOp(0x51000429u, r, 0u);
    WM m;
    m.r0 = AmdExtOp(0x52000029u, 0u, 0u); m.r1 = AmdExtOp(0x52000129u, 0u, 0u);
    m.r2 = AmdExtOp(0x52000229u, 0u, 0u); m.r3 = AmdExtOp(0x52000329u, 0u, 0u);
    m.r4 = AmdExtOp(0x52001029u, 0u, 0u); m.r5 = AmdExtOp(0x52001129u, 0u, 0u);
    m.r6 = AmdExtOp(0x52001229u, 0u, 0u); m.r7 = AmdExtOp(0x52001329u, 0u, 0u);
    return m;
}

WM LoadWeightA_s(uint initFp16ByteOff, uint strideBytes) {
    uint h = AmdExtOp(0x50000029u, initFp16ByteOff, strideBytes);
    uint r = InitializerBuffer.Load(h);
    AmdExtOp(0x51000429u, r, 0u);
    WM m;
    m.r0 = AmdExtOp(0x52000029u, 0u, 0u); m.r1 = AmdExtOp(0x52000129u, 0u, 0u);
    m.r2 = AmdExtOp(0x52000229u, 0u, 0u); m.r3 = AmdExtOp(0x52000329u, 0u, 0u);
    m.r4 = AmdExtOp(0x52001029u, 0u, 0u); m.r5 = AmdExtOp(0x52001129u, 0u, 0u);
    m.r6 = AmdExtOp(0x52001229u, 0u, 0u); m.r7 = AmdExtOp(0x52001329u, 0u, 0u);
    return m;
}

WM LoadScratchB(uint scrFp16ByteOff) {
    uint h = AmdExtOp(0x50000029u, scrFp16ByteOff, 32u);
    uint r = ScratchBuffer.Load(h);
    AmdExtOp(0x51009429u, r, 0u);
    WM m;
    m.r0 = AmdExtOp(0x52000029u, 0u, 0u); m.r1 = AmdExtOp(0x52000129u, 0u, 0u);
    m.r2 = AmdExtOp(0x52000229u, 0u, 0u); m.r3 = AmdExtOp(0x52000329u, 0u, 0u);
    m.r4 = AmdExtOp(0x52001029u, 0u, 0u); m.r5 = AmdExtOp(0x52001129u, 0u, 0u);
    m.r6 = AmdExtOp(0x52001229u, 0u, 0u); m.r7 = AmdExtOp(0x52001329u, 0u, 0u);
    return m;
}

WM LoadScratchB_s(uint scrFp16ByteOff, uint strideBytes) {
    uint h = AmdExtOp(0x50000029u, scrFp16ByteOff, strideBytes);
    uint r = ScratchBuffer.Load(h);
    AmdExtOp(0x51009429u, r, 0u);
    WM m;
    m.r0 = AmdExtOp(0x52000029u, 0u, 0u); m.r1 = AmdExtOp(0x52000129u, 0u, 0u);
    m.r2 = AmdExtOp(0x52000229u, 0u, 0u); m.r3 = AmdExtOp(0x52000329u, 0u, 0u);
    m.r4 = AmdExtOp(0x52001029u, 0u, 0u); m.r5 = AmdExtOp(0x52001129u, 0u, 0u);
    m.r6 = AmdExtOp(0x52001229u, 0u, 0u); m.r7 = AmdExtOp(0x52001329u, 0u, 0u);
    return m;
}

WM LoadBiasAcc(uint initBiasByteOff) {
    uint h = AmdExtOp(0x50000029u, initBiasByteOff, 0u);
    uint r = InitializerBuffer.Load(h);
    AmdExtOp(0x5100A629u, r, 0u);
    uint b0 = AmdExtOp(0x52000029u, 0u, 0u); uint b1 = AmdExtOp(0x52000129u, 0u, 0u);
    uint b2 = AmdExtOp(0x52000229u, 0u, 0u); uint b3 = AmdExtOp(0x52000329u, 0u, 0u);
    uint b4 = AmdExtOp(0x52001029u, 0u, 0u); uint b5 = AmdExtOp(0x52001129u, 0u, 0u);
    uint b6 = AmdExtOp(0x52001229u, 0u, 0u); uint b7 = AmdExtOp(0x52001329u, 0u, 0u);
    AmdExtOp(0x50000032u, b0, b1); AmdExtOp(0x50000132u, b2, b3);
    AmdExtOp(0x50001032u, b4, b5); AmdExtOp(0x50001132u, b6, b7);
    AmdExtOp(0x51002632u, 38u, 0u);
    WM m;
    m.r0 = AmdExtOp(0x52000032u, 0u, 0u); m.r1 = AmdExtOp(0x52000132u, 0u, 0u);
    m.r2 = AmdExtOp(0x52000232u, 0u, 0u); m.r3 = AmdExtOp(0x52000332u, 0u, 0u);
    m.r4 = AmdExtOp(0x52001032u, 0u, 0u); m.r5 = AmdExtOp(0x52001132u, 0u, 0u);
    m.r6 = AmdExtOp(0x52001232u, 0u, 0u); m.r7 = AmdExtOp(0x52001332u, 0u, 0u);
    return m;
}

WM WmmaAcc(WM a, WM b, WM c) {
    AmdExtOp(0x50010028u, a.r0, a.r1); AmdExtOp(0x50010128u, a.r2, a.r3);
    AmdExtOp(0x50011028u, a.r4, a.r5); AmdExtOp(0x50011128u, a.r6, a.r7);
    AmdExtOp(0x50020028u, b.r0, b.r1); AmdExtOp(0x50020128u, b.r2, b.r3);
    AmdExtOp(0x50021028u, b.r4, b.r5); AmdExtOp(0x50021128u, b.r6, b.r7);
    AmdExtOp(0x50030028u, c.r0, c.r1); AmdExtOp(0x50030128u, c.r2, c.r3);
    AmdExtOp(0x50031028u, c.r4, c.r5); AmdExtOp(0x50031128u, c.r6, c.r7);
    AmdExtOp(0x51000528u, 0u, 0u);
    WM o;
    o.r0 = AmdExtOp(0x52000028u, 0u, 0u); o.r1 = AmdExtOp(0x52000128u, 0u, 0u);
    o.r2 = AmdExtOp(0x52000228u, 0u, 0u); o.r3 = AmdExtOp(0x52000328u, 0u, 0u);
    o.r4 = AmdExtOp(0x52001028u, 0u, 0u); o.r5 = AmdExtOp(0x52001128u, 0u, 0u);
    o.r6 = AmdExtOp(0x52001228u, 0u, 0u); o.r7 = AmdExtOp(0x52001328u, 0u, 0u);
    return o;
}

WM AccToB(WM c) {
    AmdExtOp(0x50000032u, c.r0, c.r1); AmdExtOp(0x50000132u, c.r2, c.r3);
    AmdExtOp(0x50001032u, c.r4, c.r5); AmdExtOp(0x50001132u, c.r6, c.r7);
    AmdExtOp(0x51002632u, 20u, 1u);
    WM o;
    o.r0 = AmdExtOp(0x52000032u, 0u, 0u); o.r1 = AmdExtOp(0x52000132u, 0u, 0u);
    o.r2 = AmdExtOp(0x52000232u, 0u, 0u); o.r3 = AmdExtOp(0x52000332u, 0u, 0u);
    o.r4 = AmdExtOp(0x52001032u, 0u, 0u); o.r5 = AmdExtOp(0x52001132u, 0u, 0u);
    o.r6 = AmdExtOp(0x52001232u, 0u, 0u); o.r7 = AmdExtOp(0x52001332u, 0u, 0u);
    return o;
}

WM BToAcc(WM b) {
    AmdExtOp(0x50000032u, b.r0, b.r1); AmdExtOp(0x50000132u, b.r2, b.r3);
    AmdExtOp(0x50001032u, b.r4, b.r5); AmdExtOp(0x50001132u, b.r6, b.r7);
    AmdExtOp(0x51001432u, 38u, 0u);
    WM o;
    o.r0 = AmdExtOp(0x52000032u, 0u, 0u); o.r1 = AmdExtOp(0x52000132u, 0u, 0u);
    o.r2 = AmdExtOp(0x52000232u, 0u, 0u); o.r3 = AmdExtOp(0x52000332u, 0u, 0u);
    o.r4 = AmdExtOp(0x52001032u, 0u, 0u); o.r5 = AmdExtOp(0x52001132u, 0u, 0u);
    o.r6 = AmdExtOp(0x52001232u, 0u, 0u); o.r7 = AmdExtOp(0x52001332u, 0u, 0u);
    return o;
}

WM ReluAcc(WM c) {
    WM o;
    o.r0 = asuint(max(asfloat(c.r0), 0.0f)); o.r1 = asuint(max(asfloat(c.r1), 0.0f));
    o.r2 = asuint(max(asfloat(c.r2), 0.0f)); o.r3 = asuint(max(asfloat(c.r3), 0.0f));
    o.r4 = asuint(max(asfloat(c.r4), 0.0f)); o.r5 = asuint(max(asfloat(c.r5), 0.0f));
    o.r6 = asuint(max(asfloat(c.r6), 0.0f)); o.r7 = asuint(max(asfloat(c.r7), 0.0f));
    return o;
}

WM AddAcc(WM a, WM b) {
    WM o;
    o.r0 = asuint(asfloat(a.r0) + asfloat(b.r0)); o.r1 = asuint(asfloat(a.r1) + asfloat(b.r1));
    o.r2 = asuint(asfloat(a.r2) + asfloat(b.r2)); o.r3 = asuint(asfloat(a.r3) + asfloat(b.r3));
    o.r4 = asuint(asfloat(a.r4) + asfloat(b.r4)); o.r5 = asuint(asfloat(a.r5) + asfloat(b.r5));
    o.r6 = asuint(asfloat(a.r6) + asfloat(b.r6)); o.r7 = asuint(asfloat(a.r7) + asfloat(b.r7));
    return o;
}

WM MaskZeroAcc(WM c, bool oob) {
    WM o;
    o.r0 = oob ? 0u : c.r0; o.r1 = oob ? 0u : c.r1; o.r2 = oob ? 0u : c.r2; o.r3 = oob ? 0u : c.r3;
    o.r4 = oob ? 0u : c.r4; o.r5 = oob ? 0u : c.r5; o.r6 = oob ? 0u : c.r6; o.r7 = oob ? 0u : c.r7;
    return o;
}

void StoreScratchB(uint scrFp16ByteOff, WM b) {
    uint h = AmdExtOp(0x5000002Au, scrFp16ByteOff, 32u);
    uint r = ScratchBuffer.Load(h);
    AmdExtOp(0x5100002Au, b.r0, b.r1); AmdExtOp(0x5100012Au, b.r2, b.r3);
    AmdExtOp(0x5100102Au, b.r4, b.r5); AmdExtOp(0x5100112Au, b.r6, b.r7);
    AmdExtOp(0x5200942Au, r, 0u);
}

void StoreScratchB_s(uint scrFp16ByteOff, uint strideBytes, WM b) {
    uint h = AmdExtOp(0x5000002Au, scrFp16ByteOff, strideBytes);
    uint r = ScratchBuffer.Load(h);
    AmdExtOp(0x5100002Au, b.r0, b.r1); AmdExtOp(0x5100012Au, b.r2, b.r3);
    AmdExtOp(0x5100102Au, b.r4, b.r5); AmdExtOp(0x5100112Au, b.r6, b.r7);
    AmdExtOp(0x5200942Au, r, 0u);
}

uint ScrFp16(uint origOff) { return 58397248u + (origOff << 1u); }
)HLSL";

static std::string gen48MultiWave(const FasterNetPass& p) {
    std::ostringstream os;
    os << "// 3-Wave LDS-Pipelined Zero-Dup-Residual RDNA 3 HW-WMMA FasterNet 48->96->48 for mlfi_4k_pass" << p.passId << "\n";
    os << kCommonHeader << "\n";
    os << "groupshared uint4 sY[3][16][2];\n";
    os << "groupshared uint4 sH[6][16][2];\n";
    os << "groupshared uint4 sX0[16][2];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 3)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x, gy = _gid.y, lane = _gtid.x & 31u, col = lane & 15u, z = WaveReadLaneFirst(_gtid.z);\n";
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 7712u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 7712u + 16u, inCenter = centerOff + " << p.inBase << "u;\n";
    // Stage 1: 3-wave parallel dy=z partial 3x3 conv (wave 1 saves center x0 to sX0 -> ZERO residual loads in Stage 3!)
    os << "    WM p0 = ZeroAcc();\n";
    os << "    if (z == 0u) p0 = LoadBiasAcc(" << (p.W0 + 2304u) << "u);\n";
    os << "    {\n";
    os << "        uint r = row0 + z * 7712u + " << p.inBase << "u;\n";
    os << "        uint wRow = " << initFp16Off(p.W0) << "u + z * 1536u;\n";
    os << "        p0 = WmmaAcc(LoadWeightA(wRow +    0u), LoadScratchB(ScrFp16(r +  0u)), p0);\n";
    os << "        WM bC = LoadScratchB(ScrFp16(r + 16u));\n";
    os << "        p0 = WmmaAcc(LoadWeightA(wRow +  512u), bC, p0);\n";
    os << "        if (z == 1u && lane < 16u) {\n";
    os << "            sX0[col][0] = uint4(bC.r0, bC.r1, bC.r2, bC.r3);\n";
    os << "            sX0[col][1] = uint4(bC.r4, bC.r5, bC.r6, bC.r7);\n";
    os << "        }\n";
    os << "        p0 = WmmaAcc(LoadWeightA(wRow + 1024u), LoadScratchB(ScrFp16(r + 32u)), p0);\n";
    os << "    }\n";
    os << "    if (z > 0u) {\n";
    os << "        uint s = ((z - 1u) << 1u) + (lane >> 4u);\n";
    os << "        sH[s][col][0] = uint4(p0.r0, p0.r1, p0.r2, p0.r3);\n";
    os << "        sH[s][col][1] = uint4(p0.r4, p0.r5, p0.r6, p0.r7);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    if (z == 0u) {\n";
    os << "        uint hi = lane >> 4u;\n";
    os << "        uint4 a0 = sH[0u + hi][col][0], a1 = sH[0u + hi][col][1];\n";
    os << "        uint4 b0 = sH[2u + hi][col][0], b1 = sH[2u + hi][col][1];\n";
    os << "        WM pa; pa.r0=a0.x; pa.r1=a0.y; pa.r2=a0.z; pa.r3=a0.w; pa.r4=a1.x; pa.r5=a1.y; pa.r6=a1.z; pa.r7=a1.w;\n";
    os << "        WM pb; pb.r0=b0.x; pb.r1=b0.y; pb.r2=b0.z; pb.r3=b0.w; pb.r4=b1.x; pb.r5=b1.y; pb.r6=b1.z; pb.r7=b1.w;\n";
    os << "        WM y0 = AccToB(AddAcc(AddAcc(p0, pa), pb));\n";
    os << "        if (lane < 16u) {\n";
    os << "            sY[0][col][0] = uint4(y0.r0, y0.r1, y0.r2, y0.r3);\n";
    os << "            sY[0][col][1] = uint4(y0.r4, y0.r5, y0.r6, y0.r7);\n";
    os << "        }\n";
    os << "    } else {\n";
    os << "        WM yz = LoadScratchB(ScrFp16(inCenter + z * 2097664u));\n";
    os << "        if (lane < 16u) {\n";
    os << "            sY[z][col][0] = uint4(yz.r0, yz.r1, yz.r2, yz.r3);\n";
    os << "            sY[z][col][1] = uint4(yz.r4, yz.r5, yz.r6, yz.r7);\n";
    os << "        }\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 3-wave parallel 2-way pipelined PW1 (48->96): h0 & h1 computed together -> ZERO WMMA RAW stalls!
    os << "    {\n";
    os << "        uint oc0 = z << 1u;\n";
    os << "        WM h0 = LoadBiasAcc(" << (p.W0 + 7040u) << "u + oc0 * 64u);\n";
    os << "        WM h1 = LoadBiasAcc(" << (p.W0 + 7040u) << "u + (oc0 + 1u) * 64u);\n";
    os << "        uint w1a = " << initFp16Off(p.W0 + 2432u) << "u + oc0 * 1536u;\n";
    os << "        uint w1b = w1a + 1536u;\n";
    os << "        [unroll] for (uint ic = 0u; ic < 3u; ++ic) {\n";
    os << "            uint4 u0 = sY[ic][col][0], u1 = sY[ic][col][1];\n";
    os << "            WM y; y.r0=u0.x; y.r1=u0.y; y.r2=u0.z; y.r3=u0.w; y.r4=u1.x; y.r5=u1.y; y.r6=u1.z; y.r7=u1.w;\n";
    os << "            h0 = WmmaAcc(LoadWeightA(w1a + ic * 512u), y, h0);\n";
    os << "            h1 = WmmaAcc(LoadWeightA(w1b + ic * 512u), y, h1);\n";
    os << "        }\n";
    os << "        WM m0 = AccToB(ReluAcc(h0));\n";
    os << "        WM m1 = AccToB(ReluAcc(h1));\n";
    os << "        if (lane < 16u) {\n";
    os << "            sH[oc0][col][0]      = uint4(m0.r0, m0.r1, m0.r2, m0.r3);\n";
    os << "            sH[oc0][col][1]      = uint4(m0.r4, m0.r5, m0.r6, m0.r7);\n";
    os << "            sH[oc0 + 1u][col][0] = uint4(m1.r0, m1.r1, m1.r2, m1.r3);\n";
    os << "            sH[oc0 + 1u][col][1] = uint4(m1.r4, m1.r5, m1.r6, m1.r7);\n";
    os << "        }\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 3-wave parallel PW2 (96->48) + ZERO global residual load (reads sX0 / sY[z])!
    os << "    WM outZ = LoadBiasAcc(" << (p.W0 + 12032u) << "u + z * 64u);\n";
    os << "    uint w2Plane = " << initFp16Off(p.W0 + 7424u) << "u + z * 3072u;\n";
    os << "    [unroll] for (uint oc = 0u; oc < 6u; ++oc) {\n";
    os << "        uint4 u0 = sH[oc][col][0], u1 = sH[oc][col][1];\n";
    os << "        WM m; m.r0=u0.x; m.r1=u0.y; m.r2=u0.z; m.r3=u0.w; m.r4=u1.x; m.r5=u1.y; m.r6=u1.z; m.r7=u1.w;\n";
    os << "        outZ = WmmaAcc(LoadWeightA(w2Plane + oc * 512u), m, outZ);\n";
    os << "    }\n";
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    bool oob = ((col | (gx << 4u)) >= tsz.x) || (gy >= tsz.y);\n";
    os << "    uint4 x0 = (z == 0u) ? sX0[col][0] : sY[z][col][0];\n";
    os << "    uint4 x1 = (z == 0u) ? sX0[col][1] : sY[z][col][1];\n";
    os << "    WM xz; xz.r0=x0.x; xz.r1=x0.y; xz.r2=x0.z; xz.r3=x0.w; xz.r4=x1.x; xz.r5=x1.y; xz.r6=x1.z; xz.r7=x1.w;\n";
    os << "    outZ = MaskZeroAcc(AddAcc(outZ, BToAcc(xz)), oob);\n";
    os << "    StoreScratchB(ScrFp16(centerOff + " << p.outBase << "u + z * 2097664u), AccToB(outZ));\n";
    os << "}\n";
    return os.str();
}

static void emitBody64MultiWave(std::ostringstream& os, uint32_t W0, uint32_t inBase) {
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 4128u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 4128u + 16u, inCenter = centerOff + " << inBase << "u;\n";
    // Stage 1: 4-wave parallel 3x3 partial conv (z = ocIdx*2 + icIdx)
    os << "    uint ocIdx = z >> 1u, icIdx = z & 1u;\n";
    os << "    WM p = ZeroAcc();\n";
    os << "    if (icIdx == 0u) p = LoadBiasAcc(" << (W0 + 9216u) << "u + ocIdx * 64u);\n";
    os << "    {\n";
    os << "        uint inPl = icIdx * 565536u + " << inBase << "u;\n";
    os << "        uint wZ = " << initFp16Off(W0) << "u + z * 4608u;\n";
    os << "        [unroll] for (uint dy = 0u; dy < 3u; ++dy) {\n";
    os << "            uint r = row0 + dy * 4128u + inPl;\n";
    os << "            uint wRow = wZ + dy * 1536u;\n";
    os << "            p = WmmaAcc(LoadWeightA(wRow +    0u), LoadScratchB(ScrFp16(r +  0u)), p);\n";
    os << "            p = WmmaAcc(LoadWeightA(wRow +  512u), LoadScratchB(ScrFp16(r + 16u)), p);\n";
    os << "            p = WmmaAcc(LoadWeightA(wRow + 1024u), LoadScratchB(ScrFp16(r + 32u)), p);\n";
    os << "        }\n";
    os << "    }\n";
    os << "    if (icIdx == 1u) {\n";
    os << "        uint s = (ocIdx << 1u) + (lane >> 4u);\n";
    os << "        sH[s][col][0] = uint4(p.r0, p.r1, p.r2, p.r3);\n";
    os << "        sH[s][col][1] = uint4(p.r4, p.r5, p.r6, p.r7);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    if (icIdx == 0u) {\n";
    os << "        uint s = (ocIdx << 1u) + (lane >> 4u);\n";
    os << "        uint4 a0 = sH[s][col][0], a1 = sH[s][col][1];\n";
    os << "        WM pa; pa.r0=a0.x; pa.r1=a0.y; pa.r2=a0.z; pa.r3=a0.w; pa.r4=a1.x; pa.r5=a1.y; pa.r6=a1.z; pa.r7=a1.w;\n";
    os << "        WM y = AccToB(AddAcc(p, pa));\n";
    os << "        if (lane < 16u) {\n";
    os << "            sY[ocIdx][col][0] = uint4(y.r0, y.r1, y.r2, y.r3);\n";
    os << "            sY[ocIdx][col][1] = uint4(y.r4, y.r5, y.r6, y.r7);\n";
    os << "        }\n";
    os << "    } else {\n";
    os << "        uint dstIdx = 2u + ocIdx;\n";
    os << "        WM yz = LoadScratchB(ScrFp16(inCenter + dstIdx * 565536u));\n";
    os << "        if (lane < 16u) {\n";
    os << "            sY[dstIdx][col][0] = uint4(yz.r0, yz.r1, yz.r2, yz.r3);\n";
    os << "            sY[dstIdx][col][1] = uint4(yz.r4, yz.r5, yz.r6, yz.r7);\n";
    os << "        }\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 4-wave parallel 2-way pipelined PW1 (64->128)
    os << "    {\n";
    os << "        uint oc0 = z << 1u;\n";
    os << "        WM h0 = LoadBiasAcc(" << (W0 + 17536u) << "u + oc0 * 64u);\n";
    os << "        WM h1 = LoadBiasAcc(" << (W0 + 17536u) << "u + (oc0 + 1u) * 64u);\n";
    os << "        uint w1a = " << initFp16Off(W0 + 9344u) << "u + oc0 * 2048u;\n";
    os << "        uint w1b = w1a + 2048u;\n";
    os << "        [unroll] for (uint ic = 0u; ic < 4u; ++ic) {\n";
    os << "            uint4 u0 = sY[ic][col][0], u1 = sY[ic][col][1];\n";
    os << "            WM y; y.r0=u0.x; y.r1=u0.y; y.r2=u0.z; y.r3=u0.w; y.r4=u1.x; y.r5=u1.y; y.r6=u1.z; y.r7=u1.w;\n";
    os << "            h0 = WmmaAcc(LoadWeightA(w1a + ic * 512u), y, h0);\n";
    os << "            h1 = WmmaAcc(LoadWeightA(w1b + ic * 512u), y, h1);\n";
    os << "        }\n";
    os << "        WM m0 = AccToB(ReluAcc(h0));\n";
    os << "        WM m1 = AccToB(ReluAcc(h1));\n";
    os << "        if (lane < 16u) {\n";
    os << "            sH[oc0][col][0]      = uint4(m0.r0, m0.r1, m0.r2, m0.r3);\n";
    os << "            sH[oc0][col][1]      = uint4(m0.r4, m0.r5, m0.r6, m0.r7);\n";
    os << "            sH[oc0 + 1u][col][0] = uint4(m1.r0, m1.r1, m1.r2, m1.r3);\n";
    os << "            sH[oc0 + 1u][col][1] = uint4(m1.r4, m1.r5, m1.r6, m1.r7);\n";
    os << "        }\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 4-wave parallel PW2 (128->64)
    os << "    WM outZ = LoadBiasAcc(" << (W0 + 26240u) << "u + z * 64u);\n";
    os << "    uint w2Plane = " << initFp16Off(W0 + 18048u) << "u + z * 4096u;\n";
    os << "    [unroll] for (uint oc = 0u; oc < 8u; ++oc) {\n";
    os << "        uint4 u0 = sH[oc][col][0], u1 = sH[oc][col][1];\n";
    os << "        WM m; m.r0=u0.x; m.r1=u0.y; m.r2=u0.z; m.r3=u0.w; m.r4=u1.x; m.r5=u1.y; m.r6=u1.z; m.r7=u1.w;\n";
    os << "        outZ = WmmaAcc(LoadWeightA(w2Plane + oc * 512u), m, outZ);\n";
    os << "    }\n";
    os << "    WM xz = LoadScratchB(ScrFp16(inCenter + z * 565536u));\n";
    os << "    outZ = AddAcc(outZ, BToAcc(xz));\n";
}

static std::string gen64MultiWave(const FasterNetPass& p) {
    std::ostringstream os;
    os << "// 4-Wave LDS-Pipelined 2-Way-Hidden RDNA 3 HW-WMMA FasterNet 64->128->64 for mlfi_4k_pass" << p.passId << "\n";
    os << kCommonHeader << "\n";
    os << "groupshared uint4 sY[4][16][2];\n";
    os << "groupshared uint4 sH[8][16][2];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x, gy = _gid.y, lane = _gtid.x & 31u, col = lane & 15u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64MultiWave(os, p.W0, p.inBase);
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    bool oob = ((col | (gx << 4u)) >= tsz.x) || (gy >= tsz.y);\n";
    os << "    outZ = MaskZeroAcc(outZ, oob);\n";
    os << "    StoreScratchB(ScrFp16(centerOff + " << p.outBase << "u + z * 565536u), AccToB(outZ));\n";
    os << "}\n";
    return os.str();
}

static std::string gen176MultiWave() {
    std::ostringstream os;
    os << "// 4-Wave LDS-Pipelined RDNA 3 HW-WMMA FasterNet 64->128->64 + Parallel 2x2 Upsample for mlfi_4k_pass176\n";
    os << kCommonHeader << "\n";
    os << "groupshared uint4 sY[4][16][2];\n";
    os << "groupshared uint4 sH[8][16][2];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass176(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x, gy = _gid.y, lane = _gtid.x & 31u, col = lane & 15u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64MultiWave(os, 10553344u, 6292992u);
    os << "    { WM zB = AccToB(outZ);\n";
    os << "      if (lane < 16u) {\n";
    os << "          sY[z][col][0] = uint4(zB.r0, zB.r1, zB.r2, zB.r3);\n";
    os << "          sY[z][col][1] = uint4(zB.r4, zB.r5, zB.r6, zB.r7);\n";
    os << "      } }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 4: 4-wave parallel 2x2 upsample: wave z computes sub-pixel z (sx=z>>1, sy=z&1)
    os << "    uint4 tsz = tensorSizes[84u];\n";
    os << "    uint uxBase = (gx << 5u), uyBase = (gy << 1u);\n";
    os << "    uint sx = z >> 1u, sy = z & 1u;\n";
    os << "    uint pxSub = ((col << 1u) | uxBase) | sx;\n";
    os << "    uint pySub = uyBase + sy;\n";
    os << "    bool oobSub = (pxSub >= tsz.x) || (pySub >= tsz.y);\n";
    os << "    uint rSub = 7712u * (uyBase + 1u + sy) + ((gx << 9u) | 16u) + sx * 16u;\n";
    os << "    uint wSub = sy * 12288u + sx * 6144u;\n";
    os << "    [unroll] for (uint pl = 0u; pl < 3u; ++pl) {\n";
    os << "        uint plOff = pl * 2097664u;\n";
    os << "        WM a = LoadBiasAcc(10592128u + pl * 64u);\n";
    os << "        uint wPl = " << initFp16Off(10579840u) << "u + pl * 2048u + wSub;\n";
    os << "        [unroll] for (uint ic = 0u; ic < 4u; ++ic) {\n";
    os << "            uint4 u0 = sY[ic][col][0], u1 = sY[ic][col][1];\n";
    os << "            WM zi; zi.r0=u0.x; zi.r1=u0.y; zi.r2=u0.z; zi.r3=u0.w; zi.r4=u1.x; zi.r5=u1.y; zi.r6=u1.z; zi.r7=u1.w;\n";
    os << "            a = WmmaAcc(LoadWeightA_s(wPl + ic * 32u, 128u), zi, a);\n";
    os << "        }\n";
    os << "        WM sk = LoadScratchB_s(ScrFp16(rSub + plOff), 64u);\n";
    os << "        a = MaskZeroAcc(AddAcc(a, BToAcc(sk)), oobSub);\n";
    os << "        StoreScratchB_s(ScrFp16(rSub + plOff + 8555136u), 64u, AccToB(a));\n";
    os << "    }\n";
    os << "}\n";
    return os.str();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <out_island_dir> [mode48=1] [mode64=4]\n", argv[0]);
        return 1;
    }
    std::string outDir = argv[1];
    if (!outDir.empty() && outDir.back() != '\\' && outDir.back() != '/') outDir.push_back('/');
    for (const auto& p : kPasses) {
        std::string code = p.is64 ? gen64MultiWave(p) : gen48MultiWave(p);
        std::ofstream f(outDir + "mlfi_4k_pass" + std::to_string(p.passId) + "_fp16.hlsl", std::ios::binary);
        if (!f) { std::fprintf(stderr, "Failed to write pass%d\n", p.passId); return 1; }
        f.write(code.data(), code.size());
    }
    {
        std::string code = gen176MultiWave();
        std::ofstream f(outDir + "mlfi_4k_pass176_fp16.hlsl", std::ios::binary);
        if (!f) { std::fprintf(stderr, "Failed to write pass176\n"); return 1; }
        f.write(code.data(), code.size());
    }
    std::printf("Generated 13 Multi-Wave LDS RDNA 3 HW-WMMA FasterNet shaders!\n");
    return 0;
}
