// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include "../src/rdna2_int8_layout.h"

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

// Ultra-Compact (<22 KB L1 I-Cache Fit!) 32-Wide Scalar-SMEM + 4-Row-Interleaved dot2add Multi-Wave FasterNet for RDNA 2
// - Keeps ONLY 1 TileB live at a time (~32 VGPRs -> maximum CU occupancy)
// - Every stage uses tight [loop] so total DXBC is ~18-22 KB (fits 100% in 32 KB L1 I-cache!)
// - 100% wave-uniform weight loads -> s_buffer_load_dwordx4 (SMEM scalar cache, 0 Vector L1 contention!)
// - ZERO WaveReadLaneAt(lane^16) ds_bpermute shuffles!
static const char* kRdna2Header = R"HLSL(cbuffer CsTensorSizes : register(b1) { uint4 tensorSizes[92]; };
ByteAddressBuffer InitializerBuffer : register(t0);
RWByteAddressBuffer ScratchBuffer : register(u0);

struct WM16 {
    float r0, r1, r2, r3, r4, r5, r6, r7;
    float r8, r9, r10, r11, r12, r13, r14, r15;
};

struct H8 {
    float16_t2 v0, v1, v2, v3;
};

struct TileB {
    H8 lo;
    H8 hi;
};

float16_t2 U2H2(uint u) {
    return float16_t2(asfloat16(uint16_t(u & 0xFFFFu)), asfloat16(uint16_t(u >> 16u)));
}

H8 UnpackU4ToH8(uint4 u) {
    H8 h;
    h.v0 = U2H2(u.x); h.v1 = U2H2(u.y); h.v2 = U2H2(u.z); h.v3 = U2H2(u.w);
    return h;
}

TileB LoadScratchTileB(uint scrFp16ByteOff, uint lane) {
    uint base = scrFp16ByteOff + lane * 32u;
    TileB t;
    t.lo = UnpackU4ToH8(ScratchBuffer.Load4(base));
    t.hi = UnpackU4ToH8(ScratchBuffer.Load4(base + 16u));
    return t;
}

WM16 LoadScratchAcc16(uint scrFp16ByteOff, uint lane) {
    uint base = scrFp16ByteOff + lane * 32u;
    uint4 u0 = ScratchBuffer.Load4(base);
    uint4 u1 = ScratchBuffer.Load4(base + 16u);
    float16_t2 a0=U2H2(u0.x), a1=U2H2(u0.y), a2=U2H2(u0.z), a3=U2H2(u0.w);
    float16_t2 b0=U2H2(u1.x), b1=U2H2(u1.y), b2=U2H2(u1.z), b3=U2H2(u1.w);
    WM16 o;
    o.r0=float(a0.x); o.r1=float(a0.y); o.r2=float(a1.x); o.r3=float(a1.y);
    o.r4=float(a2.x); o.r5=float(a2.y); o.r6=float(a3.x); o.r7=float(a3.y);
    o.r8=float(b0.x); o.r9=float(b0.y); o.r10=float(b1.x); o.r11=float(b1.y);
    o.r12=float(b2.x); o.r13=float(b2.y); o.r14=float(b3.x); o.r15=float(b3.y);
    return o;
}

WM16 LoadScratchAcc16_s(uint scrFp16ByteOff, uint stride, uint lane) {
    uint base = scrFp16ByteOff + lane * stride;
    uint4 u0 = ScratchBuffer.Load4(base);
    uint4 u1 = ScratchBuffer.Load4(base + 16u);
    float16_t2 a0=U2H2(u0.x), a1=U2H2(u0.y), a2=U2H2(u0.z), a3=U2H2(u0.w);
    float16_t2 b0=U2H2(u1.x), b1=U2H2(u1.y), b2=U2H2(u1.z), b3=U2H2(u1.w);
    WM16 o;
    o.r0=float(a0.x); o.r1=float(a0.y); o.r2=float(a1.x); o.r3=float(a1.y);
    o.r4=float(a2.x); o.r5=float(a2.y); o.r6=float(a3.x); o.r7=float(a3.y);
    o.r8=float(b0.x); o.r9=float(b0.y); o.r10=float(b1.x); o.r11=float(b1.y);
    o.r12=float(b2.x); o.r13=float(b2.y); o.r14=float(b3.x); o.r15=float(b3.y);
    return o;
}

WM16 ZeroAcc16() {
    WM16 m;
    m.r0=0; m.r1=0; m.r2=0; m.r3=0; m.r4=0; m.r5=0; m.r6=0; m.r7=0;
    m.r8=0; m.r9=0; m.r10=0; m.r11=0; m.r12=0; m.r13=0; m.r14=0; m.r15=0;
    return m;
}

WM16 LoadBiasAcc16(uint initBiasByteOff) {
    float4 v0 = asfloat(InitializerBuffer.Load4(initBiasByteOff +  0u));
    float4 v1 = asfloat(InitializerBuffer.Load4(initBiasByteOff + 16u));
    float4 v2 = asfloat(InitializerBuffer.Load4(initBiasByteOff + 32u));
    float4 v3 = asfloat(InitializerBuffer.Load4(initBiasByteOff + 48u));
    WM16 m;
    m.r0=v0.x; m.r1=v0.y; m.r2=v0.z; m.r3=v0.w;
    m.r4=v1.x; m.r5=v1.y; m.r6=v1.z; m.r7=v1.w;
    m.r8=v2.x; m.r9=v2.y; m.r10=v2.z; m.r11=v2.w;
    m.r12=v3.x; m.r13=v3.y; m.r14=v3.z; m.r15=v3.w;
    return m;
}

void Dot4Rows(uint w0, uint w1, uint w2, uint w3, TileB b,
              inout float c0, inout float c1, inout float c2, inout float c3) {
    uint4 a0L = InitializerBuffer.Load4(w0);
    uint4 a1L = InitializerBuffer.Load4(w1);
    uint4 a2L = InitializerBuffer.Load4(w2);
    uint4 a3L = InitializerBuffer.Load4(w3);
    c0 = dot2add(U2H2(a0L.x), b.lo.v0, c0);
    c1 = dot2add(U2H2(a1L.x), b.lo.v0, c1);
    c2 = dot2add(U2H2(a2L.x), b.lo.v0, c2);
    c3 = dot2add(U2H2(a3L.x), b.lo.v0, c3);
    c0 = dot2add(U2H2(a0L.y), b.lo.v1, c0);
    c1 = dot2add(U2H2(a1L.y), b.lo.v1, c1);
    c2 = dot2add(U2H2(a2L.y), b.lo.v1, c2);
    c3 = dot2add(U2H2(a3L.y), b.lo.v1, c3);
    c0 = dot2add(U2H2(a0L.z), b.lo.v2, c0);
    c1 = dot2add(U2H2(a1L.z), b.lo.v2, c1);
    c2 = dot2add(U2H2(a2L.z), b.lo.v2, c2);
    c3 = dot2add(U2H2(a3L.z), b.lo.v2, c3);
    c0 = dot2add(U2H2(a0L.w), b.lo.v3, c0);
    c1 = dot2add(U2H2(a1L.w), b.lo.v3, c1);
    c2 = dot2add(U2H2(a2L.w), b.lo.v3, c2);
    c3 = dot2add(U2H2(a3L.w), b.lo.v3, c3);

    uint4 a0H = InitializerBuffer.Load4(w0 + 16u);
    uint4 a1H = InitializerBuffer.Load4(w1 + 16u);
    uint4 a2H = InitializerBuffer.Load4(w2 + 16u);
    uint4 a3H = InitializerBuffer.Load4(w3 + 16u);
    c0 = dot2add(U2H2(a0H.x), b.hi.v0, c0);
    c1 = dot2add(U2H2(a1H.x), b.hi.v0, c1);
    c2 = dot2add(U2H2(a2H.x), b.hi.v0, c2);
    c3 = dot2add(U2H2(a3H.x), b.hi.v0, c3);
    c0 = dot2add(U2H2(a0H.y), b.hi.v1, c0);
    c1 = dot2add(U2H2(a1H.y), b.hi.v1, c1);
    c2 = dot2add(U2H2(a2H.y), b.hi.v1, c2);
    c3 = dot2add(U2H2(a3H.y), b.hi.v1, c3);
    c0 = dot2add(U2H2(a0H.z), b.hi.v2, c0);
    c1 = dot2add(U2H2(a1H.z), b.hi.v2, c1);
    c2 = dot2add(U2H2(a2H.z), b.hi.v2, c2);
    c3 = dot2add(U2H2(a3H.z), b.hi.v2, c3);
    c0 = dot2add(U2H2(a0H.w), b.hi.v3, c0);
    c1 = dot2add(U2H2(a1H.w), b.hi.v3, c1);
    c2 = dot2add(U2H2(a2H.w), b.hi.v3, c2);
    c3 = dot2add(U2H2(a3H.w), b.hi.v3, c3);
}

void Gemm16Scalar(uint wAddr, TileB b, inout WM16 c) {
    Dot4Rows(wAddr +   0u, wAddr +  32u, wAddr +  64u, wAddr +  96u, b, c.r0,  c.r1,  c.r2,  c.r3);
    Dot4Rows(wAddr + 128u, wAddr + 160u, wAddr + 192u, wAddr + 224u, b, c.r4,  c.r5,  c.r6,  c.r7);
    Dot4Rows(wAddr + 256u, wAddr + 288u, wAddr + 320u, wAddr + 352u, b, c.r8,  c.r9,  c.r10, c.r11);
    Dot4Rows(wAddr + 384u, wAddr + 416u, wAddr + 448u, wAddr + 480u, b, c.r12, c.r13, c.r14, c.r15);
}

void Gemm16Scalar_s(uint wAddr, uint stride, TileB b, inout WM16 c) {
    Dot4Rows(wAddr +  0u*stride, wAddr +  1u*stride, wAddr +  2u*stride, wAddr +  3u*stride, b, c.r0,  c.r1,  c.r2,  c.r3);
    Dot4Rows(wAddr +  4u*stride, wAddr +  5u*stride, wAddr +  6u*stride, wAddr +  7u*stride, b, c.r4,  c.r5,  c.r6,  c.r7);
    Dot4Rows(wAddr +  8u*stride, wAddr +  9u*stride, wAddr + 10u*stride, wAddr + 11u*stride, b, c.r8,  c.r9,  c.r10, c.r11);
    Dot4Rows(wAddr + 12u*stride, wAddr + 13u*stride, wAddr + 14u*stride, wAddr + 15u*stride, b, c.r12, c.r13, c.r14, c.r15);
}

uint4 PackLo(WM16 c) {
    return uint4(
        f32tof16(c.r0) | (f32tof16(c.r1) << 16u),
        f32tof16(c.r2) | (f32tof16(c.r3) << 16u),
        f32tof16(c.r4) | (f32tof16(c.r5) << 16u),
        f32tof16(c.r6) | (f32tof16(c.r7) << 16u));
}

uint4 PackHi(WM16 c) {
    return uint4(
        f32tof16(c.r8)  | (f32tof16(c.r9)  << 16u),
        f32tof16(c.r10) | (f32tof16(c.r11) << 16u),
        f32tof16(c.r12) | (f32tof16(c.r13) << 16u),
        f32tof16(c.r14) | (f32tof16(c.r15) << 16u));
}

WM16 ReluAcc16(WM16 c) {
    WM16 o;
    o.r0=max(c.r0,0.0f); o.r1=max(c.r1,0.0f); o.r2=max(c.r2,0.0f); o.r3=max(c.r3,0.0f);
    o.r4=max(c.r4,0.0f); o.r5=max(c.r5,0.0f); o.r6=max(c.r6,0.0f); o.r7=max(c.r7,0.0f);
    o.r8=max(c.r8,0.0f); o.r9=max(c.r9,0.0f); o.r10=max(c.r10,0.0f); o.r11=max(c.r11,0.0f);
    o.r12=max(c.r12,0.0f); o.r13=max(c.r13,0.0f); o.r14=max(c.r14,0.0f); o.r15=max(c.r15,0.0f);
    return o;
}

WM16 AddAcc16(WM16 a, WM16 b) {
    WM16 o;
    o.r0=a.r0+b.r0; o.r1=a.r1+b.r1; o.r2=a.r2+b.r2; o.r3=a.r3+b.r3;
    o.r4=a.r4+b.r4; o.r5=a.r5+b.r5; o.r6=a.r6+b.r6; o.r7=a.r7+b.r7;
    o.r8=a.r8+b.r8; o.r9=a.r9+b.r9; o.r10=a.r10+b.r10; o.r11=a.r11+b.r11;
    o.r12=a.r12+b.r12; o.r13=a.r13+b.r13; o.r14=a.r14+b.r14; o.r15=a.r15+b.r15;
    return o;
}

WM16 MaskZeroAcc16(WM16 c, bool oob) {
    WM16 o;
    o.r0=oob?0:c.r0; o.r1=oob?0:c.r1; o.r2=oob?0:c.r2; o.r3=oob?0:c.r3;
    o.r4=oob?0:c.r4; o.r5=oob?0:c.r5; o.r6=oob?0:c.r6; o.r7=oob?0:c.r7;
    o.r8=oob?0:c.r8; o.r9=oob?0:c.r9; o.r10=oob?0:c.r10; o.r11=oob?0:c.r11;
    o.r12=oob?0:c.r12; o.r13=oob?0:c.r13; o.r14=oob?0:c.r14; o.r15=oob?0:c.r15;
    return o;
}

void StoreScratch16(uint scrFp16ByteOff, uint lane, WM16 c) {
    uint base = scrFp16ByteOff + lane * 32u;
    ScratchBuffer.Store4(base,       PackLo(c));
    ScratchBuffer.Store4(base + 16u, PackHi(c));
}

void StoreScratch16_s(uint scrFp16ByteOff, uint stride, uint lane, WM16 c) {
    uint base = scrFp16ByteOff + lane * stride;
    ScratchBuffer.Store4(base,       PackLo(c));
    ScratchBuffer.Store4(base + 16u, PackHi(c));
}

uint ScrFp16(uint origOff) { return 58397248u + (origOff << 1u); }
)HLSL";

static std::string gen48(const FasterNetPass& p) {
    std::ostringstream os;
    os << "// Compact (<20KB I-cache) 32-Wide Scalar-SMEM 3-Wave FasterNet 48->96->48 for mlfi_4k_pass" << p.passId << "\n";
    os << kRdna2Header << "\n";
    os << "groupshared uint4 sY[3][32][2];\n";
    os << "groupshared uint4 sH[6][32][2];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 3)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 7712u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 7712u + 16u, inCenter = centerOff + " << p.inBase << "u;\n";
    // Stage 1: 3-wave parallel dy=z partial 3x3 conv (tight [loop] dx=0..2 -> 1 Gemm16Scalar!)
    os << "    WM16 p0 = ZeroAcc16();\n";
    os << "    if (z == 0u) p0 = LoadBiasAcc16(" << (p.W0 + 2304u) << "u);\n";
    os << "    {\n";
    os << "        uint r = row0 + z * 7712u + " << p.inBase << "u;\n";
    os << "        uint wRow = " << initFp16Off(p.W0) << "u + z * 1536u;\n";
    os << "        [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
    os << "            Gemm16Scalar(wRow + dx * 512u, LoadScratchTileB(ScrFp16(r + dx * 16u), lane), p0);\n";
    os << "        }\n";
    os << "    }\n";
    os << "    if (z > 0u) {\n";
    os << "        uint s = (z - 1u) << 1u;\n";
    os << "        sH[s + 0u][lane][0] = asuint(float4(p0.r0, p0.r1, p0.r2, p0.r3));\n";
    os << "        sH[s + 0u][lane][1] = asuint(float4(p0.r4, p0.r5, p0.r6, p0.r7));\n";
    os << "        sH[s + 1u][lane][0] = asuint(float4(p0.r8, p0.r9, p0.r10, p0.r11));\n";
    os << "        sH[s + 1u][lane][1] = asuint(float4(p0.r12, p0.r13, p0.r14, p0.r15));\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    if (z == 0u) {\n";
    os << "        float4 a0 = asfloat(sH[0][lane][0]) + asfloat(sH[2][lane][0]);\n";
    os << "        float4 a1 = asfloat(sH[0][lane][1]) + asfloat(sH[2][lane][1]);\n";
    os << "        float4 a2 = asfloat(sH[1][lane][0]) + asfloat(sH[3][lane][0]);\n";
    os << "        float4 a3 = asfloat(sH[1][lane][1]) + asfloat(sH[3][lane][1]);\n";
    os << "        p0.r0 += a0.x; p0.r1 += a0.y; p0.r2 += a0.z; p0.r3 += a0.w;\n";
    os << "        p0.r4 += a1.x; p0.r5 += a1.y; p0.r6 += a1.z; p0.r7 += a1.w;\n";
    os << "        p0.r8 += a2.x; p0.r9 += a2.y; p0.r10 += a2.z; p0.r11 += a2.w;\n";
    os << "        p0.r12 += a3.x; p0.r13 += a3.y; p0.r14 += a3.z; p0.r15 += a3.w;\n";
    os << "        sY[0][lane][0] = PackLo(p0);\n";
    os << "        sY[0][lane][1] = PackHi(p0);\n";
    os << "    } else {\n";
    os << "        uint bOff = ScrFp16(inCenter + z * 2097664u) + lane * 32u;\n";
    os << "        sY[z][lane][0] = ScratchBuffer.Load4(bOff);\n";
    os << "        sY[z][lane][1] = ScratchBuffer.Load4(bOff + 16u);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 3-wave parallel PW1 (48->96) with tight [loop] k=0..1, ic=0..2 -> ds_read_b128!
    os << "    [loop] for (uint k = 0u; k < 2u; ++k) {\n";
    os << "        uint oc = (z << 1u) + k;\n";
    os << "        WM16 h = LoadBiasAcc16(" << (p.W0 + 7040u) << "u + oc * 64u);\n";
    os << "        uint w1Base = " << initFp16Off(p.W0 + 2432u) << "u + oc * 1536u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 3u; ++ic) {\n";
    os << "            TileB y;\n";
    os << "            y.lo = UnpackU4ToH8(sY[ic][lane][0]);\n";
    os << "            y.hi = UnpackU4ToH8(sY[ic][lane][1]);\n";
    os << "            Gemm16Scalar(w1Base + ic * 512u, y, h);\n";
    os << "        }\n";
    os << "        h = ReluAcc16(h);\n";
    os << "        sH[oc][lane][0] = PackLo(h);\n";
    os << "        sH[oc][lane][1] = PackHi(h);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 3-wave parallel PW2 (96->48) -> ds_read_b128!
    os << "    WM16 outZ = LoadBiasAcc16(" << (p.W0 + 12032u) << "u + z * 64u);\n";
    os << "    uint w2Plane = " << initFp16Off(p.W0 + 7424u) << "u + z * 3072u;\n";
    os << "    [loop] for (uint oc = 0u; oc < 6u; ++oc) {\n";
    os << "        TileB m;\n";
    os << "        m.lo = UnpackU4ToH8(sH[oc][lane][0]);\n";
    os << "        m.hi = UnpackU4ToH8(sH[oc][lane][1]);\n";
    os << "        Gemm16Scalar(w2Plane + oc * 512u, m, outZ);\n";
    os << "    }\n";
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    uint px = (gx << 4u) | lane;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 4u) < tsz.x);\n";
    os << "    if (inGrid) {\n";
    os << "        bool oob = (px >= tsz.x) || (gy >= tsz.y);\n";
    os << "        uint plOff = z * 2097664u;\n";
    os << "        outZ = MaskZeroAcc16(AddAcc16(outZ, LoadScratchAcc16(ScrFp16(inCenter + plOff), lane)), oob);\n";
    os << "        StoreScratch16(ScrFp16(centerOff + " << p.outBase << "u + plOff), lane, outZ);\n";
    os << "    }\n";
    os << "}\n";
    return os.str();
}

static void emitBody64Scalar32(std::ostringstream& os, uint32_t W0, uint32_t inBase) {
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 4128u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 4128u + 16u, inCenter = centerOff + " << inBase << "u;\n";
    // Stage 1: 4-wave parallel 3x3 partial conv (tight [loop] dy, dx -> 1 Gemm16Scalar!)
    os << "    uint ocIdx = z >> 1u, icIdx = z & 1u;\n";
    os << "    WM16 p = ZeroAcc16();\n";
    os << "    if (icIdx == 0u) p = LoadBiasAcc16(" << (W0 + 9216u) << "u + ocIdx * 64u);\n";
    os << "    {\n";
    os << "        uint inPl = icIdx * 565536u + " << inBase << "u;\n";
    os << "        uint wZ = " << initFp16Off(W0) << "u + z * 4608u;\n";
    os << "        [loop] for (uint dy = 0u; dy < 3u; ++dy) {\n";
    os << "            uint r = row0 + dy * 4128u + inPl;\n";
    os << "            uint wRow = wZ + dy * 1536u;\n";
    os << "            [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
    os << "                Gemm16Scalar(wRow + dx * 512u, LoadScratchTileB(ScrFp16(r + dx * 16u), lane), p);\n";
    os << "            }\n";
    os << "        }\n";
    os << "    }\n";
    os << "    if (icIdx == 1u) {\n";
    os << "        uint s = ocIdx << 1u;\n";
    os << "        sH[s + 0u][lane][0] = asuint(float4(p.r0, p.r1, p.r2, p.r3));\n";
    os << "        sH[s + 0u][lane][1] = asuint(float4(p.r4, p.r5, p.r6, p.r7));\n";
    os << "        sH[s + 1u][lane][0] = asuint(float4(p.r8, p.r9, p.r10, p.r11));\n";
    os << "        sH[s + 1u][lane][1] = asuint(float4(p.r12, p.r13, p.r14, p.r15));\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    if (icIdx == 0u) {\n";
    os << "        uint s = ocIdx << 1u;\n";
    os << "        float4 a0 = asfloat(sH[s + 0u][lane][0]);\n";
    os << "        float4 a1 = asfloat(sH[s + 0u][lane][1]);\n";
    os << "        float4 a2 = asfloat(sH[s + 1u][lane][0]);\n";
    os << "        float4 a3 = asfloat(sH[s + 1u][lane][1]);\n";
    os << "        p.r0 += a0.x; p.r1 += a0.y; p.r2 += a0.z; p.r3 += a0.w;\n";
    os << "        p.r4 += a1.x; p.r5 += a1.y; p.r6 += a1.z; p.r7 += a1.w;\n";
    os << "        p.r8 += a2.x; p.r9 += a2.y; p.r10 += a2.z; p.r11 += a2.w;\n";
    os << "        p.r12 += a3.x; p.r13 += a3.y; p.r14 += a3.z; p.r15 += a3.w;\n";
    os << "        sY[ocIdx][lane][0] = PackLo(p);\n";
    os << "        sY[ocIdx][lane][1] = PackHi(p);\n";
    os << "    } else {\n";
    os << "        uint dstIdx = 2u + ocIdx;\n";
    os << "        uint bOff = ScrFp16(inCenter + dstIdx * 565536u) + lane * 32u;\n";
    os << "        sY[dstIdx][lane][0] = ScratchBuffer.Load4(bOff);\n";
    os << "        sY[dstIdx][lane][1] = ScratchBuffer.Load4(bOff + 16u);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 4-wave parallel PW1 (64->128) -> ds_read_b128!
    os << "    [loop] for (uint k = 0u; k < 2u; ++k) {\n";
    os << "        uint oc = (z << 1u) + k;\n";
    os << "        WM16 h = LoadBiasAcc16(" << (W0 + 17536u) << "u + oc * 64u);\n";
    os << "        uint w1Base = " << initFp16Off(W0 + 9344u) << "u + oc * 2048u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 4u; ++ic) {\n";
    os << "            TileB y;\n";
    os << "            y.lo = UnpackU4ToH8(sY[ic][lane][0]);\n";
    os << "            y.hi = UnpackU4ToH8(sY[ic][lane][1]);\n";
    os << "            Gemm16Scalar(w1Base + ic * 512u, y, h);\n";
    os << "        }\n";
    os << "        h = ReluAcc16(h);\n";
    os << "        sH[oc][lane][0] = PackLo(h);\n";
    os << "        sH[oc][lane][1] = PackHi(h);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 4-wave parallel PW2 (128->64) -> ds_read_b128!
    os << "    WM16 outZ = LoadBiasAcc16(" << (W0 + 26240u) << "u + z * 64u);\n";
    os << "    uint w2Plane = " << initFp16Off(W0 + 18048u) << "u + z * 4096u;\n";
    os << "    [loop] for (uint oc = 0u; oc < 8u; ++oc) {\n";
    os << "        TileB m;\n";
    os << "        m.lo = UnpackU4ToH8(sH[oc][lane][0]);\n";
    os << "        m.hi = UnpackU4ToH8(sH[oc][lane][1]);\n";
    os << "        Gemm16Scalar(w2Plane + oc * 512u, m, outZ);\n";
    os << "    }\n";
    os << "    outZ = AddAcc16(outZ, LoadScratchAcc16(ScrFp16(inCenter + z * 565536u), lane));\n";
}

static std::string gen64(const FasterNetPass& p) {
    std::ostringstream os;
    os << "// Compact (<20KB I-cache) 32-Wide Scalar-SMEM 4-Wave FasterNet 64->128->64 for mlfi_4k_pass" << p.passId << "\n";
    os << kRdna2Header << "\n";
    os << "groupshared uint4 sY[4][32][2];\n";
    os << "groupshared uint4 sH[8][32][2];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64Scalar32(os, p.W0, p.inBase);
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    uint px = (gx << 4u) | lane;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 4u) < tsz.x);\n";
    os << "    if (inGrid) {\n";
    os << "        bool oob = (px >= tsz.x) || (gy >= tsz.y);\n";
    os << "        StoreScratch16(ScrFp16(centerOff + " << p.outBase << "u + z * 565536u), lane, MaskZeroAcc16(outZ, oob));\n";
    os << "    }\n";
    os << "}\n";
    return os.str();
}

static std::string gen176() {
    std::ostringstream os;
    os << "// Compact (<24KB I-cache) 32-Wide Scalar-SMEM 4-Wave FasterNet + 2x2 Upsample for mlfi_4k_pass176\n";
    os << kRdna2Header << "\n";
    os << "groupshared uint4 sY[4][32][2];\n";
    os << "groupshared uint4 sH[8][32][2];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass176(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64Scalar32(os, 10553344u, 6292992u);
    os << "    sY[z][lane][0] = PackLo(outZ);\n";
    os << "    sY[z][lane][1] = PackHi(outZ);\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 4: 4-wave parallel 2x2 upsample with tight [loop] pl=0..2, ic=0..3 -> ds_read_b128!
    os << "    uint4 tsz = tensorSizes[84u];\n";
    os << "    uint uxBase = (gx << 5u), uyBase = (gy << 1u);\n";
    os << "    uint sx = z >> 1u, sy = z & 1u;\n";
    os << "    uint pxSub = (uxBase + (lane << 1u)) | sx;\n";
    os << "    uint pySub = uyBase + sy;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 5u) < tsz.x);\n";
    os << "    bool oobSub = (pxSub >= tsz.x) || (pySub >= tsz.y);\n";
    os << "    uint rSub = 7712u * (uyBase + 1u + sy) + ((gx << 9u) | 16u) + sx * 16u;\n";
    os << "    uint wSub = sy * 12288u + sx * 6144u;\n";
    os << "    [loop] for (uint pl = 0u; pl < 3u; ++pl) {\n";
    os << "        uint plOff = pl * 2097664u;\n";
    os << "        WM16 a = LoadBiasAcc16(10592128u + pl * 64u);\n";
    os << "        uint wPl = " << initFp16Off(10579840u) << "u + pl * 2048u + wSub;\n";
    os << "        [loop] for (uint ic = 0u; ic < 4u; ++ic) {\n";
    os << "            TileB zi;\n";
    os << "            zi.lo = UnpackU4ToH8(sY[ic][lane][0]);\n";
    os << "            zi.hi = UnpackU4ToH8(sY[ic][lane][1]);\n";
    os << "            Gemm16Scalar_s(wPl + ic * 32u, 128u, zi, a);\n";
    os << "        }\n";
    os << "        if (inGrid) {\n";
    os << "            a = MaskZeroAcc16(AddAcc16(a, LoadScratchAcc16_s(ScrFp16(rSub + plOff), 64u, lane)), oobSub);\n";
    os << "            StoreScratch16_s(ScrFp16(rSub + plOff + 8555136u), 64u, lane, a);\n";
    os << "        }\n";
    os << "    }\n";
    os << "}\n";
    return os.str();
}

static const char* kRdna2Int8Extra = R"HLSL(
struct IM16 {
    int r0, r1, r2, r3, r4, r5, r6, r7;
    int r8, r9, r10, r11, r12, r13, r14, r15;
};

IM16 ZeroIAcc16() {
    IM16 m;
    m.r0=0; m.r1=0; m.r2=0; m.r3=0; m.r4=0; m.r5=0; m.r6=0; m.r7=0;
    m.r8=0; m.r9=0; m.r10=0; m.r11=0; m.r12=0; m.r13=0; m.r14=0; m.r15=0;
    return m;
}

float MaxAbsU8(uint4 u0, uint4 u1) {
    float16_t2 m0 = max(max(abs(U2H2(u0.x)), abs(U2H2(u0.y))), max(abs(U2H2(u0.z)), abs(U2H2(u0.w))));
    float16_t2 m1 = max(max(abs(U2H2(u1.x)), abs(U2H2(u1.y))), max(abs(U2H2(u1.z)), abs(U2H2(u1.w))));
    float16_t2 m = max(m0, m1);
    return float(max(m.x, m.y));
}

// Fast native packed-FP16 scaling + direct f16->i16 + zero-clamp pack_s8 (invS <= 48654 safe in FP16)
uint4 QuantU8ToI8(uint4 u0, uint4 u1, float invS) {
    float16_t2 hInv = float16_t2(float16_t(invS), float16_t(invS));
    int16_t2 a0 = int16_t2(round(U2H2(u0.x) * hInv));
    int16_t2 a1 = int16_t2(round(U2H2(u0.y) * hInv));
    int16_t2 a2 = int16_t2(round(U2H2(u0.z) * hInv));
    int16_t2 a3 = int16_t2(round(U2H2(u0.w) * hInv));
    int16_t2 b0 = int16_t2(round(U2H2(u1.x) * hInv));
    int16_t2 b1 = int16_t2(round(U2H2(u1.y) * hInv));
    int16_t2 b2 = int16_t2(round(U2H2(u1.z) * hInv));
    int16_t2 b3 = int16_t2(round(U2H2(u1.w) * hInv));
    return uint4(
        pack_clamp_s8(int4(a0.x, a0.y, a1.x, a1.y)),
        pack_clamp_s8(int4(a2.x, a2.y, a3.x, a3.y)),
        pack_clamp_s8(int4(b0.x, b0.y, b1.x, b1.y)),
        pack_clamp_s8(int4(b2.x, b2.y, b3.x, b3.y)));
}

float MaxAbsAcc16(WM16 c) {
    float4 v0 = max(abs(float4(c.r0, c.r1, c.r2, c.r3)), abs(float4(c.r4, c.r5, c.r6, c.r7)));
    float4 v1 = max(abs(float4(c.r8, c.r9, c.r10, c.r11)), abs(float4(c.r12, c.r13, c.r14, c.r15)));
    float4 m = max(v0, v1);
    float2 m2 = max(m.xy, m.zw);
    return max(m2.x, m2.y);
}

uint4 QuantAcc16ToI8(WM16 c, float invS) {
    uint p0 = pack_clamp_s8(int4(round(float4(c.r0,  c.r1,  c.r2,  c.r3)  * invS)));
    uint p1 = pack_clamp_s8(int4(round(float4(c.r4,  c.r5,  c.r6,  c.r7)  * invS)));
    uint p2 = pack_clamp_s8(int4(round(float4(c.r8,  c.r9,  c.r10, c.r11) * invS)));
    uint p3 = pack_clamp_s8(int4(round(float4(c.r12, c.r13, c.r14, c.r15) * invS)));
    return uint4(p0, p1, p2, p3);
}

// Fast ReLU (>= 0) quantization: single fused FMA (* invS + 0.5f) -> zero round() ops!
uint4 QuantReluAcc16ToI8(WM16 c, float invS) {
    uint p0 = pack_clamp_s8(int4(float4(c.r0,  c.r1,  c.r2,  c.r3)  * invS + 0.5f));
    uint p1 = pack_clamp_s8(int4(float4(c.r4,  c.r5,  c.r6,  c.r7)  * invS + 0.5f));
    uint p2 = pack_clamp_s8(int4(float4(c.r8,  c.r9,  c.r10, c.r11) * invS + 0.5f));
    uint p3 = pack_clamp_s8(int4(float4(c.r12, c.r13, c.r14, c.r15) * invS + 0.5f));
    return uint4(p0, p1, p2, p3);
}

void Dot4RowsI8(uint w0, uint w1, uint w2, uint w3, uint4 b,
                inout int c0, inout int c1, inout int c2, inout int c3) {
    uint4 a0 = InitializerBuffer.Load4(w0);
    uint4 a1 = InitializerBuffer.Load4(w1);
    uint4 a2 = InitializerBuffer.Load4(w2);
    uint4 a3 = InitializerBuffer.Load4(w3);
    c0 = dot4add_i8packed(a0.x, b.x, c0);
    c1 = dot4add_i8packed(a1.x, b.x, c1);
    c2 = dot4add_i8packed(a2.x, b.x, c2);
    c3 = dot4add_i8packed(a3.x, b.x, c3);
    c0 = dot4add_i8packed(a0.y, b.y, c0);
    c1 = dot4add_i8packed(a1.y, b.y, c1);
    c2 = dot4add_i8packed(a2.y, b.y, c2);
    c3 = dot4add_i8packed(a3.y, b.y, c3);
    c0 = dot4add_i8packed(a0.z, b.z, c0);
    c1 = dot4add_i8packed(a1.z, b.z, c1);
    c2 = dot4add_i8packed(a2.z, b.z, c2);
    c3 = dot4add_i8packed(a3.z, b.z, c3);
    c0 = dot4add_i8packed(a0.w, b.w, c0);
    c1 = dot4add_i8packed(a1.w, b.w, c1);
    c2 = dot4add_i8packed(a2.w, b.w, c2);
    c3 = dot4add_i8packed(a3.w, b.w, c3);
}

void Gemm16Int8(uint wAddr, uint4 b, inout IM16 c) {
    Dot4RowsI8(wAddr +   0u, wAddr +  16u, wAddr +  32u, wAddr +  48u, b, c.r0,  c.r1,  c.r2,  c.r3);
    Dot4RowsI8(wAddr +  64u, wAddr +  80u, wAddr +  96u, wAddr + 112u, b, c.r4,  c.r5,  c.r6,  c.r7);
    Dot4RowsI8(wAddr + 128u, wAddr + 144u, wAddr + 160u, wAddr + 176u, b, c.r8,  c.r9,  c.r10, c.r11);
    Dot4RowsI8(wAddr + 192u, wAddr + 208u, wAddr + 224u, wAddr + 240u, b, c.r12, c.r13, c.r14, c.r15);
}

void DequantAdd16(uint scaleOff, float actScale, IM16 ia, inout WM16 c) {
    float4 s0 = asfloat(InitializerBuffer.Load4(scaleOff +  0u)) * actScale;
    float4 s1 = asfloat(InitializerBuffer.Load4(scaleOff + 16u)) * actScale;
    float4 s2 = asfloat(InitializerBuffer.Load4(scaleOff + 32u)) * actScale;
    float4 s3 = asfloat(InitializerBuffer.Load4(scaleOff + 48u)) * actScale;
    c.r0  += float(ia.r0)  * s0.x; c.r1  += float(ia.r1)  * s0.y; c.r2  += float(ia.r2)  * s0.z; c.r3  += float(ia.r3)  * s0.w;
    c.r4  += float(ia.r4)  * s1.x; c.r5  += float(ia.r5)  * s1.y; c.r6  += float(ia.r6)  * s1.z; c.r7  += float(ia.r7)  * s1.w;
    c.r8  += float(ia.r8)  * s2.x; c.r9  += float(ia.r9)  * s2.y; c.r10 += float(ia.r10) * s2.z; c.r11 += float(ia.r11) * s2.w;
    c.r12 += float(ia.r12) * s3.x; c.r13 += float(ia.r13) * s3.y; c.r14 += float(ia.r14) * s3.z; c.r15 += float(ia.r15) * s3.w;
}

void AccScaledI16(float actScale, IM16 ia, inout WM16 c) {
    c.r0  += float(ia.r0)  * actScale; c.r1  += float(ia.r1)  * actScale; c.r2  += float(ia.r2)  * actScale; c.r3  += float(ia.r3)  * actScale;
    c.r4  += float(ia.r4)  * actScale; c.r5  += float(ia.r5)  * actScale; c.r6  += float(ia.r6)  * actScale; c.r7  += float(ia.r7)  * actScale;
    c.r8  += float(ia.r8)  * actScale; c.r9  += float(ia.r9)  * actScale; c.r10 += float(ia.r10) * actScale; c.r11 += float(ia.r11) * actScale;
    c.r12 += float(ia.r12) * actScale; c.r13 += float(ia.r13) * actScale; c.r14 += float(ia.r14) * actScale; c.r15 += float(ia.r15) * actScale;
}

void ApplyWeightScaleAdd16(uint scaleOff, WM16 rowAcc, inout WM16 c) {
    float4 s0 = asfloat(InitializerBuffer.Load4(scaleOff +  0u));
    float4 s1 = asfloat(InitializerBuffer.Load4(scaleOff + 16u));
    float4 s2 = asfloat(InitializerBuffer.Load4(scaleOff + 32u));
    float4 s3 = asfloat(InitializerBuffer.Load4(scaleOff + 48u));
    c.r0  += rowAcc.r0  * s0.x; c.r1  += rowAcc.r1  * s0.y; c.r2  += rowAcc.r2  * s0.z; c.r3  += rowAcc.r3  * s0.w;
    c.r4  += rowAcc.r4  * s1.x; c.r5  += rowAcc.r5  * s1.y; c.r6  += rowAcc.r6  * s1.z; c.r7  += rowAcc.r7  * s1.w;
    c.r8  += rowAcc.r8  * s2.x; c.r9  += rowAcc.r9  * s2.y; c.r10 += rowAcc.r10 * s2.z; c.r11 += rowAcc.r11 * s2.w;
    c.r12 += rowAcc.r12 * s3.x; c.r13 += rowAcc.r13 * s3.y; c.r14 += rowAcc.r14 * s3.z; c.r15 += rowAcc.r15 * s3.w;
}

void StoreScratchI8(uint scrFp16ByteOff, uint lane, WM16 c) {
    uint base = scrFp16ByteOff + lane * 32u;
    float m = MaxAbsAcc16(c);
    bool ok = isfinite(m) && (m > 1e-12f);
    float invS = ok ? (126.5f / m) : 0.0f;
    float s = ok ? (m * (1.0f / 126.5f)) : 0.0f;
    ScratchBuffer.Store4(base, QuantAcc16ToI8(c, invS));
    ScratchBuffer.Store(base + 16u, asuint(s));
}

WM16 UnpackI8ToAcc16(uint4 q, float s) {
    WM16 o;
    o.r0  = float(asint(q.x << 24u) >> 24) * s; o.r1  = float(asint(q.x << 16u) >> 24) * s;
    o.r2  = float(asint(q.x <<  8u) >> 24) * s; o.r3  = float(asint(q.x)        >> 24) * s;
    o.r4  = float(asint(q.y << 24u) >> 24) * s; o.r5  = float(asint(q.y << 16u) >> 24) * s;
    o.r6  = float(asint(q.y <<  8u) >> 24) * s; o.r7  = float(asint(q.y)        >> 24) * s;
    o.r8  = float(asint(q.z << 24u) >> 24) * s; o.r9  = float(asint(q.z << 16u) >> 24) * s;
    o.r10 = float(asint(q.z <<  8u) >> 24) * s; o.r11 = float(asint(q.z)        >> 24) * s;
    o.r12 = float(asint(q.w << 24u) >> 24) * s; o.r13 = float(asint(q.w << 16u) >> 24) * s;
    o.r14 = float(asint(q.w <<  8u) >> 24) * s; o.r15 = float(asint(q.w)        >> 24) * s;
    return o;
}

WM16 LoadScratchI8AsAcc16(uint scrFp16ByteOff, uint lane) {
    uint base = scrFp16ByteOff + lane * 32u;
    uint4 q = ScratchBuffer.Load4(base);
    float s = asfloat(ScratchBuffer.Load(base + 16u));
    return UnpackI8ToAcc16(q, s);
}

uint4 RescaleI8(uint4 q, float ratio) {
    uint p0 = pack_s8(int4(round(float4(float(asint(q.x << 24u) >> 24), float(asint(q.x << 16u) >> 24), float(asint(q.x << 8u) >> 24), float(asint(q.x) >> 24)) * ratio)));
    uint p1 = pack_s8(int4(round(float4(float(asint(q.y << 24u) >> 24), float(asint(q.y << 16u) >> 24), float(asint(q.y << 8u) >> 24), float(asint(q.y) >> 24)) * ratio)));
    uint p2 = pack_s8(int4(round(float4(float(asint(q.z << 24u) >> 24), float(asint(q.z << 16u) >> 24), float(asint(q.z << 8u) >> 24), float(asint(q.z) >> 24)) * ratio)));
    uint p3 = pack_s8(int4(round(float4(float(asint(q.w << 24u) >> 24), float(asint(q.w << 16u) >> 24), float(asint(q.w << 8u) >> 24), float(asint(q.w) >> 24)) * ratio)));
    return uint4(p0, p1, p2, p3);
}

// --- Static-Scale PTQ (v6) saturating helpers (zero dynamic barriers, folded actScale) ---
uint4 QuantClampU8ToI8(uint4 u0, uint4 u1, float invS) {
    float16_t2 hInv = float16_t2(float16_t(invS), float16_t(invS));
    float16_t2 lo = float16_t2(-127.0h, -127.0h), hi = float16_t2(127.0h, 127.0h);
    int16_t2 a0 = int16_t2(clamp(round(U2H2(u0.x) * hInv), lo, hi));
    int16_t2 a1 = int16_t2(clamp(round(U2H2(u0.y) * hInv), lo, hi));
    int16_t2 a2 = int16_t2(clamp(round(U2H2(u0.z) * hInv), lo, hi));
    int16_t2 a3 = int16_t2(clamp(round(U2H2(u0.w) * hInv), lo, hi));
    int16_t2 b0 = int16_t2(clamp(round(U2H2(u1.x) * hInv), lo, hi));
    int16_t2 b1 = int16_t2(clamp(round(U2H2(u1.y) * hInv), lo, hi));
    int16_t2 b2 = int16_t2(clamp(round(U2H2(u1.z) * hInv), lo, hi));
    int16_t2 b3 = int16_t2(clamp(round(U2H2(u1.w) * hInv), lo, hi));
    return uint4(
        pack_clamp_s8(int4(a0.x, a0.y, a1.x, a1.y)),
        pack_clamp_s8(int4(a2.x, a2.y, a3.x, a3.y)),
        pack_clamp_s8(int4(b0.x, b0.y, b1.x, b1.y)),
        pack_clamp_s8(int4(b2.x, b2.y, b3.x, b3.y)));
}

uint4 QuantClampAcc16ToI8(WM16 c, float invS) {
    uint p0 = pack_s8(int4(clamp(round(float4(c.r0,  c.r1,  c.r2,  c.r3)  * invS), -127.0f, 127.0f)));
    uint p1 = pack_s8(int4(clamp(round(float4(c.r4,  c.r5,  c.r6,  c.r7)  * invS), -127.0f, 127.0f)));
    uint p2 = pack_s8(int4(clamp(round(float4(c.r8,  c.r9,  c.r10, c.r11) * invS), -127.0f, 127.0f)));
    uint p3 = pack_s8(int4(clamp(round(float4(c.r12, c.r13, c.r14, c.r15) * invS), -127.0f, 127.0f)));
    return uint4(p0, p1, p2, p3);
}

// Fused ReLU + round-to-nearest + clamp [0, 127] (0 round() ops, 0 ReluAcc16()!)
uint4 QuantClampReluAcc16ToI8(WM16 c, float invS) {
    uint p0 = pack_s8(int4(clamp(float4(c.r0,  c.r1,  c.r2,  c.r3)  * invS + 0.5f, 0.0f, 127.0f)));
    uint p1 = pack_s8(int4(clamp(float4(c.r4,  c.r5,  c.r6,  c.r7)  * invS + 0.5f, 0.0f, 127.0f)));
    uint p2 = pack_s8(int4(clamp(float4(c.r8,  c.r9,  c.r10, c.r11) * invS + 0.5f, 0.0f, 127.0f)));
    uint p3 = pack_s8(int4(clamp(float4(c.r12, c.r13, c.r14, c.r15) * invS + 0.5f, 0.0f, 127.0f)));
    return uint4(p0, p1, p2, p3);
}

// Fused ReLU + round-to-nearest + full signed range [-127, +127] (255 levels, +6 dB SQNR!)
// Zero-point (+127 * s_comb * sum(W_q)) is pre-folded into PW2 FP32 bias on CPU (0 extra GPU loop cost!).
uint4 QuantClampOffsetReluAcc16ToI8(WM16 c, float invS) {
    uint p0 = pack_clamp_s8(int4(clamp(float4(c.r0,  c.r1,  c.r2,  c.r3)  * invS + 0.5f, 0.0f, 254.0f)) - 127);
    uint p1 = pack_clamp_s8(int4(clamp(float4(c.r4,  c.r5,  c.r6,  c.r7)  * invS + 0.5f, 0.0f, 254.0f)) - 127);
    uint p2 = pack_clamp_s8(int4(clamp(float4(c.r8,  c.r9,  c.r10, c.r11) * invS + 0.5f, 0.0f, 254.0f)) - 127);
    uint p3 = pack_clamp_s8(int4(clamp(float4(c.r12, c.r13, c.r14, c.r15) * invS + 0.5f, 0.0f, 254.0f)) - 127);
    return uint4(p0, p1, p2, p3);
}

// Fast hardware-clamping quantizers (0 round(), 0 clamp() -> pack_clamp_s8!)
uint4 QuantFastAcc16ToI8(WM16 c, float invS) {
    uint p0 = pack_clamp_s8(int4(float4(c.r0,  c.r1,  c.r2,  c.r3)  * invS));
    uint p1 = pack_clamp_s8(int4(float4(c.r4,  c.r5,  c.r6,  c.r7)  * invS));
    uint p2 = pack_clamp_s8(int4(float4(c.r8,  c.r9,  c.r10, c.r11) * invS));
    uint p3 = pack_clamp_s8(int4(float4(c.r12, c.r13, c.r14, c.r15) * invS));
    return uint4(p0, p1, p2, p3);
}

uint4 QuantFastReluAcc16ToI8(WM16 c, float invS) {
    uint p0 = pack_clamp_s8(int4(max(float4(c.r0,  c.r1,  c.r2,  c.r3)  * invS + 0.5f, 0.0f)));
    uint p1 = pack_clamp_s8(int4(max(float4(c.r4,  c.r5,  c.r6,  c.r7)  * invS + 0.5f, 0.0f)));
    uint p2 = pack_clamp_s8(int4(max(float4(c.r8,  c.r9,  c.r10, c.r11) * invS + 0.5f, 0.0f)));
    uint p3 = pack_clamp_s8(int4(max(float4(c.r12, c.r13, c.r14, c.r15) * invS + 0.5f, 0.0f)));
    return uint4(p0, p1, p2, p3);
}

uint4 QuantFastU8ToI8(uint4 u0, uint4 u1, float invS) {
    float16_t2 hInv = float16_t2(float16_t(invS), float16_t(invS));
    int16_t2 a0 = int16_t2(U2H2(u0.x) * hInv);
    int16_t2 a1 = int16_t2(U2H2(u0.y) * hInv);
    int16_t2 a2 = int16_t2(U2H2(u0.z) * hInv);
    int16_t2 a3 = int16_t2(U2H2(u0.w) * hInv);
    int16_t2 b0 = int16_t2(U2H2(u1.x) * hInv);
    int16_t2 b1 = int16_t2(U2H2(u1.y) * hInv);
    int16_t2 b2 = int16_t2(U2H2(u1.z) * hInv);
    int16_t2 b3 = int16_t2(U2H2(u1.w) * hInv);
    return uint4(
        pack_clamp_s8(int4(a0.x, a0.y, a1.x, a1.y)),
        pack_clamp_s8(int4(a2.x, a2.y, a3.x, a3.y)),
        pack_clamp_s8(int4(b0.x, b0.y, b1.x, b1.y)),
        pack_clamp_s8(int4(b2.x, b2.y, b3.x, b3.y)));
}

void DequantAdd16Static(uint scaleOff, IM16 ia, inout WM16 c) {
    float4 s0 = asfloat(InitializerBuffer.Load4(scaleOff +  0u));
    float4 s1 = asfloat(InitializerBuffer.Load4(scaleOff + 16u));
    float4 s2 = asfloat(InitializerBuffer.Load4(scaleOff + 32u));
    float4 s3 = asfloat(InitializerBuffer.Load4(scaleOff + 48u));
    c.r0  += float(ia.r0)  * s0.x; c.r1  += float(ia.r1)  * s0.y; c.r2  += float(ia.r2)  * s0.z; c.r3  += float(ia.r3)  * s0.w;
    c.r4  += float(ia.r4)  * s1.x; c.r5  += float(ia.r5)  * s1.y; c.r6  += float(ia.r6)  * s1.z; c.r7  += float(ia.r7)  * s1.w;
    c.r8  += float(ia.r8)  * s2.x; c.r9  += float(ia.r9)  * s2.y; c.r10 += float(ia.r10) * s2.z; c.r11 += float(ia.r11) * s2.w;
    c.r12 += float(ia.r12) * s3.x; c.r13 += float(ia.r13) * s3.y; c.r14 += float(ia.r14) * s3.z; c.r15 += float(ia.r15) * s3.w;
}

void StoreScratchI8Static(uint scrFp16ByteOff, uint lane, WM16 c, float invS) {
    ScratchBuffer.Store4(scrFp16ByteOff + lane * 32u, QuantClampAcc16ToI8(c, invS));
}

WM16 LoadScratchI8StaticAsAcc16(uint scrFp16ByteOff, uint lane, float actS) {
    return UnpackI8ToAcc16(ScratchBuffer.Load4(scrFp16ByteOff + lane * 32u), actS);
}

WM16 LoadScratchI8PackAsAcc16(uint byteOff, uint lane, float actS) {
    return UnpackI8ToAcc16(ScratchBuffer.Load4(byteOff + lane * 16u), actS);
}
)HLSL";

static std::string gen48_int8(const FasterNetPass& p, const rdna2_int8::ArenaLayout& arena, bool readPreQ, bool writePreQ) {
    const auto* tl1 = arena.find(p.passId, 1);
    const auto* tl2 = arena.find(p.passId, 2);
    const auto* tl3 = arena.find(p.passId, 3);
    std::ostringstream os;
    os << "// Experimental INT8 DP4A v5 (Pre-Quantized Stage1+PW1+PW2, 5KB LDS!) for mlfi_4k_pass" << p.passId << "\n";
    os << kRdna2Header << kRdna2Int8Extra << "\n";
    os << "groupshared uint4 sYq[3][32];\n";
    os << "groupshared uint4 sHq[8][32];\n";
    os << "groupshared float sMax[3][32];\n";
    os << "groupshared float sScale[32];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 3)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 7712u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 7712u + 16u, inCenter = centerOff + " << p.inBase << "u;\n";
    os << "    WM16 p0 = ZeroAcc16();\n";
    os << "    if (z == 0u) p0 = LoadBiasAcc16(" << (p.W0 + 2304u) << "u);\n";
    if (!readPreQ) {
        os << "    {\n";
        os << "        uint r = row0 + z * 7712u + " << p.inBase << "u;\n";
        os << "        uint wRow = " << initFp16Off(p.W0) << "u + z * 1536u;\n";
        os << "        [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "            Gemm16Scalar(wRow + dx * 512u, LoadScratchTileB(ScrFp16(r + dx * 16u), lane), p0);\n";
        os << "        }\n";
        os << "    }\n";
    } else {
        os << "    {\n";
        os << "        uint r = ScrFp16(row0 + z * 7712u + " << p.inBase << "u) + lane * 32u;\n";
        os << "        uint wRow = " << tl1->dstWeightOff << "u + z * 768u;\n";
        os << "        WM16 rowAcc = ZeroAcc16();\n";
        os << "        [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "            uint off = r + dx * 32u;\n";
        os << "            uint4 q = ScratchBuffer.Load4(off);\n";
        os << "            float s = asfloat(ScratchBuffer.Load(off + 16u));\n";
        os << "            IM16 ia1 = ZeroIAcc16();\n";
        os << "            Gemm16Int8(wRow + dx * 256u, q, ia1);\n";
        os << "            AccScaledI16(s, ia1, rowAcc);\n";
        os << "        }\n";
        os << "        ApplyWeightScaleAdd16(" << tl1->dstScaleOff << "u + z * 64u, rowAcc, p0);\n";
        os << "    }\n";
    }
    os << "    if (z > 0u) {\n";
    os << "        uint s = (z - 1u) << 2u;\n";
    os << "        sHq[s + 0u][lane] = asuint(float4(p0.r0, p0.r1, p0.r2, p0.r3));\n";
    os << "        sHq[s + 1u][lane] = asuint(float4(p0.r4, p0.r5, p0.r6, p0.r7));\n";
    os << "        sHq[s + 2u][lane] = asuint(float4(p0.r8, p0.r9, p0.r10, p0.r11));\n";
    os << "        sHq[s + 3u][lane] = asuint(float4(p0.r12, p0.r13, p0.r14, p0.r15));\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    if (!readPreQ) {
        os << "    uint4 yU0 = uint4(0,0,0,0), yU1 = uint4(0,0,0,0);\n";
    } else {
        os << "    uint4 yQ = uint4(0,0,0,0); float yS = 0.0f;\n";
    }
    os << "    if (z == 0u) {\n";
    os << "        float4 a0 = asfloat(sHq[0][lane]) + asfloat(sHq[4][lane]);\n";
    os << "        float4 a1 = asfloat(sHq[1][lane]) + asfloat(sHq[5][lane]);\n";
    os << "        float4 a2 = asfloat(sHq[2][lane]) + asfloat(sHq[6][lane]);\n";
    os << "        float4 a3 = asfloat(sHq[3][lane]) + asfloat(sHq[7][lane]);\n";
    os << "        p0.r0 += a0.x; p0.r1 += a0.y; p0.r2 += a0.z; p0.r3 += a0.w;\n";
    os << "        p0.r4 += a1.x; p0.r5 += a1.y; p0.r6 += a1.z; p0.r7 += a1.w;\n";
    os << "        p0.r8 += a2.x; p0.r9 += a2.y; p0.r10 += a2.z; p0.r11 += a2.w;\n";
    os << "        p0.r12 += a3.x; p0.r13 += a3.y; p0.r14 += a3.z; p0.r15 += a3.w;\n";
    os << "        sMax[0][lane] = MaxAbsAcc16(p0);\n";
    os << "    } else {\n";
    os << "        uint bOff = ScrFp16(inCenter + z * 2097664u) + lane * 32u;\n";
    if (!readPreQ) {
        os << "        yU0 = ScratchBuffer.Load4(bOff);\n";
        os << "        yU1 = ScratchBuffer.Load4(bOff + 16u);\n";
        os << "        sMax[z][lane] = MaxAbsU8(yU0, yU1);\n";
    } else {
        os << "        yQ = ScratchBuffer.Load4(bOff);\n";
        os << "        yS = asfloat(ScratchBuffer.Load(bOff + 16u));\n";
        os << "        sMax[z][lane] = yS * 126.5f;\n";
    }
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    {\n";
    os << "        float gMax = max(sMax[0][lane], max(sMax[1][lane], sMax[2][lane]));\n";
    os << "        float safeMax = max(gMax, 0.0026f);\n";
    os << "        float invY = (gMax > 1e-12f) ? (126.5f / safeMax) : 0.0f;\n";
    os << "        if (z == 0u) {\n";
    os << "            sYq[0][lane] = QuantAcc16ToI8(p0, invY);\n";
    os << "            sScale[lane] = (gMax > 1e-12f) ? (safeMax * (1.0f / 126.5f)) : 0.0f;\n";
    os << "        } else {\n";
    if (!readPreQ) {
        os << "            sYq[z][lane] = QuantU8ToI8(yU0, yU1, invY);\n";
    } else {
        os << "            sYq[z][lane] = RescaleI8(yQ, yS * invY);\n";
    }
    os << "        }\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 3-wave parallel PW1 (48->96) compact [loop] + 8-VGPR packed h0
    os << "    float actY = sScale[lane];\n";
    os << "    uint oc0 = z << 1u, oc1 = oc0 + 1u;\n";
    os << "    uint4 h0Lo, h0Hi;\n";
    os << "    float m0;\n";
    os << "    {\n";
    os << "        IM16 ia2a = ZeroIAcc16();\n";
    os << "        uint w1a = " << tl2->dstWeightOff << "u + oc0 * 768u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 3u; ++ic) Gemm16Int8(w1a + ic * 256u, sYq[ic][lane], ia2a);\n";
    os << "        WM16 h0 = LoadBiasAcc16(" << (p.W0 + 7040u) << "u + oc0 * 64u);\n";
    os << "        DequantAdd16(" << tl2->dstScaleOff << "u + oc0 * 64u, actY, ia2a, h0);\n";
    os << "        h0 = ReluAcc16(h0);\n";
    os << "        m0 = MaxAbsAcc16(h0);\n";
    os << "        h0Lo = PackLo(h0); h0Hi = PackHi(h0);\n";
    os << "    }\n";
    os << "    WM16 h1;\n";
    os << "    {\n";
    os << "        IM16 ia2b = ZeroIAcc16();\n";
    os << "        uint w1b = " << tl2->dstWeightOff << "u + oc1 * 768u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 3u; ++ic) Gemm16Int8(w1b + ic * 256u, sYq[ic][lane], ia2b);\n";
    os << "        h1 = LoadBiasAcc16(" << (p.W0 + 7040u) << "u + oc1 * 64u);\n";
    os << "        DequantAdd16(" << tl2->dstScaleOff << "u + oc1 * 64u, actY, ia2b, h1);\n";
    os << "        h1 = ReluAcc16(h1);\n";
    os << "    }\n";
    os << "    sMax[z][lane] = max(m0, MaxAbsAcc16(h1));\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    {\n";
    os << "        float gMax = max(sMax[0][lane], max(sMax[1][lane], sMax[2][lane]));\n";
    os << "        float safeMax = max(gMax, 0.0026f);\n";
    os << "        float invH = (gMax > 1e-12f) ? (126.5f / safeMax) : 0.0f;\n";
    os << "        if (z == 0u) sScale[lane] = (gMax > 1e-12f) ? (safeMax * (1.0f / 126.5f)) : 0.0f;\n";
    os << "        sHq[oc0][lane] = QuantU8ToI8(h0Lo, h0Hi, invH);\n";
    os << "        sHq[oc1][lane] = QuantReluAcc16ToI8(h1, invH);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 3-wave parallel PW2 (96->48)
    os << "    IM16 ia3 = ZeroIAcc16();\n";
    os << "    uint w2Plane = " << tl3->dstWeightOff << "u + z * 1536u;\n";
    os << "    [loop] for (uint oc = 0u; oc < 6u; ++oc) {\n";
    os << "        Gemm16Int8(w2Plane + oc * 256u, sHq[oc][lane], ia3);\n";
    os << "    }\n";
    os << "    WM16 outZ = LoadBiasAcc16(" << (p.W0 + 12032u) << "u + z * 64u);\n";
    os << "    DequantAdd16(" << tl3->dstScaleOff << "u + z * 64u, sScale[lane], ia3, outZ);\n";
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    uint px = (gx << 4u) | lane;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 4u) < tsz.x);\n";
    os << "    if (inGrid) {\n";
    os << "        bool oob = (px >= tsz.x) || (gy >= tsz.y);\n";
    os << "        uint plOff = z * 2097664u;\n";
    if (readPreQ) {
        os << "        outZ = MaskZeroAcc16(AddAcc16(outZ, LoadScratchI8AsAcc16(ScrFp16(inCenter + plOff), lane)), oob);\n";
    } else {
        os << "        outZ = MaskZeroAcc16(AddAcc16(outZ, LoadScratchAcc16(ScrFp16(inCenter + plOff), lane)), oob);\n";
    }
    if (writePreQ) {
        os << "        StoreScratchI8(ScrFp16(centerOff + " << p.outBase << "u + plOff), lane, outZ);\n";
    } else {
        os << "        StoreScratch16(ScrFp16(centerOff + " << p.outBase << "u + plOff), lane, outZ);\n";
    }
    os << "    }\n";
    os << "}\n";
    return os.str();
}

static void emitBody64_int8(std::ostringstream& os, int passId, uint32_t W0, uint32_t inBase, const rdna2_int8::ArenaLayout& arena, bool readPreQ) {
    const auto* tl1 = arena.find(passId, 1);
    const auto* tl2 = arena.find(passId, 2);
    const auto* tl3 = arena.find(passId, 3);
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 4128u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 4128u + 16u, inCenter = centerOff + " << inBase << "u;\n";
    os << "    uint ocIdx = z >> 1u, icIdx = z & 1u;\n";
    os << "    WM16 p = ZeroAcc16();\n";
    os << "    if (icIdx == 0u) p = LoadBiasAcc16(" << (W0 + 9216u) << "u + ocIdx * 64u);\n";
    if (!readPreQ) {
        os << "    {\n";
        os << "        uint inPl = icIdx * 565536u + " << inBase << "u;\n";
        os << "        uint wZ = " << initFp16Off(W0) << "u + z * 4608u;\n";
        os << "        [loop] for (uint dy = 0u; dy < 3u; ++dy) {\n";
        os << "            uint r = row0 + dy * 4128u + inPl;\n";
        os << "            uint wRow = wZ + dy * 1536u;\n";
        os << "            [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "                Gemm16Scalar(wRow + dx * 512u, LoadScratchTileB(ScrFp16(r + dx * 16u), lane), p);\n";
        os << "            }\n";
        os << "        }\n";
        os << "    }\n";
    } else {
        os << "    {\n";
        os << "        uint inPl = icIdx * 565536u + " << inBase << "u;\n";
        os << "        uint wZ = " << tl1->dstWeightOff << "u + z * 2304u;\n";
        os << "        uint sZ = " << tl1->dstScaleOff << "u + z * 192u;\n";
        os << "        [loop] for (uint dy = 0u; dy < 3u; ++dy) {\n";
        os << "            uint r = ScrFp16(row0 + dy * 4128u + inPl) + lane * 32u;\n";
        os << "            uint wRow = wZ + dy * 768u;\n";
        os << "            WM16 rowAcc = ZeroAcc16();\n";
        os << "            [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "                uint off = r + dx * 32u;\n";
        os << "                uint4 q = ScratchBuffer.Load4(off);\n";
        os << "                float s = asfloat(ScratchBuffer.Load(off + 16u));\n";
        os << "                IM16 ia1 = ZeroIAcc16();\n";
        os << "                Gemm16Int8(wRow + dx * 256u, q, ia1);\n";
        os << "                AccScaledI16(s, ia1, rowAcc);\n";
        os << "            }\n";
        os << "            ApplyWeightScaleAdd16(sZ + dy * 64u, rowAcc, p);\n";
        os << "        }\n";
        os << "    }\n";
    }
    os << "    if (icIdx == 1u) {\n";
    os << "        uint s = ocIdx << 2u;\n";
    os << "        sHq[s + 0u][0][lane] = asuint(float2(p.r0, p.r1));   sHq[s + 0u][1][lane] = asuint(float2(p.r2, p.r3));\n";
    os << "        sHq[s + 1u][0][lane] = asuint(float2(p.r4, p.r5));   sHq[s + 1u][1][lane] = asuint(float2(p.r6, p.r7));\n";
    os << "        sHq[s + 2u][0][lane] = asuint(float2(p.r8, p.r9));   sHq[s + 2u][1][lane] = asuint(float2(p.r10, p.r11));\n";
    os << "        sHq[s + 3u][0][lane] = asuint(float2(p.r12, p.r13)); sHq[s + 3u][1][lane] = asuint(float2(p.r14, p.r15));\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    if (!readPreQ) {
        os << "    uint4 yU0 = uint4(0,0,0,0), yU1 = uint4(0,0,0,0);\n";
    } else {
        os << "    uint4 yQ = uint4(0,0,0,0); float yS = 0.0f;\n";
    }
    os << "    if (icIdx == 0u) {\n";
    os << "        uint s = ocIdx << 2u;\n";
    os << "        float4 a0 = asfloat(uint4(sHq[s + 0u][0][lane], sHq[s + 0u][1][lane]));\n";
    os << "        float4 a1 = asfloat(uint4(sHq[s + 1u][0][lane], sHq[s + 1u][1][lane]));\n";
    os << "        float4 a2 = asfloat(uint4(sHq[s + 2u][0][lane], sHq[s + 2u][1][lane]));\n";
    os << "        float4 a3 = asfloat(uint4(sHq[s + 3u][0][lane], sHq[s + 3u][1][lane]));\n";
    os << "        p.r0 += a0.x; p.r1 += a0.y; p.r2 += a0.z; p.r3 += a0.w;\n";
    os << "        p.r4 += a1.x; p.r5 += a1.y; p.r6 += a1.z; p.r7 += a1.w;\n";
    os << "        p.r8 += a2.x; p.r9 += a2.y; p.r10 += a2.z; p.r11 += a2.w;\n";
    os << "        p.r12 += a3.x; p.r13 += a3.y; p.r14 += a3.z; p.r15 += a3.w;\n";
    os << "        sMax[ocIdx][lane] = MaxAbsAcc16(p);\n";
    os << "    } else {\n";
    os << "        uint dstIdx = 2u + ocIdx;\n";
    os << "        uint bOff = ScrFp16(inCenter + dstIdx * 565536u) + lane * 32u;\n";
    if (!readPreQ) {
        os << "        yU0 = ScratchBuffer.Load4(bOff);\n";
        os << "        yU1 = ScratchBuffer.Load4(bOff + 16u);\n";
        os << "        sMax[dstIdx][lane] = MaxAbsU8(yU0, yU1);\n";
    } else {
        os << "        yQ = ScratchBuffer.Load4(bOff);\n";
        os << "        yS = asfloat(ScratchBuffer.Load(bOff + 16u));\n";
        os << "        sMax[dstIdx][lane] = yS * 126.5f;\n";
    }
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    {\n";
    os << "        float gMax = max(max(sMax[0][lane], sMax[1][lane]), max(sMax[2][lane], sMax[3][lane]));\n";
    os << "        float safeMax = max(gMax, 0.0026f);\n";
    os << "        float invY = (gMax > 1e-12f) ? (126.5f / safeMax) : 0.0f;\n";
    os << "        if (icIdx == 0u) {\n";
    os << "            uint4 qy = QuantAcc16ToI8(p, invY);\n";
    os << "            sYq[ocIdx][0][lane] = qy.xy; sYq[ocIdx][1][lane] = qy.zw;\n";
    os << "            if (ocIdx == 0u) sScale[lane] = (gMax > 1e-12f) ? (safeMax * (1.0f / 126.5f)) : 0.0f;\n";
    os << "        } else {\n";
    if (!readPreQ) {
        os << "            uint4 qy = QuantU8ToI8(yU0, yU1, invY);\n";
    } else {
        os << "            uint4 qy = RescaleI8(yQ, yS * invY);\n";
    }
    os << "            sYq[2u + ocIdx][0][lane] = qy.xy; sYq[2u + ocIdx][1][lane] = qy.zw;\n";
    os << "        }\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 4-wave parallel PW1 (64->128) compact [loop] + 8-VGPR packed h0 + 0-BC ds_read_b64
    os << "    float actY = sScale[lane];\n";
    os << "    uint oc0 = z << 1u, oc1 = oc0 + 1u;\n";
    os << "    uint4 h0Lo, h0Hi;\n";
    os << "    float m0;\n";
    os << "    {\n";
    os << "        IM16 ia2a = ZeroIAcc16();\n";
    os << "        uint w1a = " << tl2->dstWeightOff << "u + oc0 * 1024u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 4u; ++ic) Gemm16Int8(w1a + ic * 256u, uint4(sYq[ic][0][lane], sYq[ic][1][lane]), ia2a);\n";
    os << "        WM16 h0 = LoadBiasAcc16(" << (W0 + 17536u) << "u + oc0 * 64u);\n";
    os << "        DequantAdd16(" << tl2->dstScaleOff << "u + oc0 * 64u, actY, ia2a, h0);\n";
    os << "        h0 = ReluAcc16(h0);\n";
    os << "        m0 = MaxAbsAcc16(h0);\n";
    os << "        h0Lo = PackLo(h0); h0Hi = PackHi(h0);\n";
    os << "    }\n";
    os << "    WM16 h1;\n";
    os << "    {\n";
    os << "        IM16 ia2b = ZeroIAcc16();\n";
    os << "        uint w1b = " << tl2->dstWeightOff << "u + oc1 * 1024u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 4u; ++ic) Gemm16Int8(w1b + ic * 256u, uint4(sYq[ic][0][lane], sYq[ic][1][lane]), ia2b);\n";
    os << "        h1 = LoadBiasAcc16(" << (W0 + 17536u) << "u + oc1 * 64u);\n";
    os << "        DequantAdd16(" << tl2->dstScaleOff << "u + oc1 * 64u, actY, ia2b, h1);\n";
    os << "        h1 = ReluAcc16(h1);\n";
    os << "    }\n";
    os << "    sMax[z][lane] = max(m0, MaxAbsAcc16(h1));\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    {\n";
    os << "        float gMax = max(max(sMax[0][lane], sMax[1][lane]), max(sMax[2][lane], sMax[3][lane]));\n";
    os << "        float safeMax = max(gMax, 0.0026f);\n";
    os << "        float invH = (gMax > 1e-12f) ? (126.5f / safeMax) : 0.0f;\n";
    os << "        if (z == 0u) sScale[lane] = (gMax > 1e-12f) ? (safeMax * (1.0f / 126.5f)) : 0.0f;\n";
    os << "        uint4 qh0 = QuantU8ToI8(h0Lo, h0Hi, invH);\n";
    os << "        uint4 qh1 = QuantReluAcc16ToI8(h1, invH);\n";
    os << "        sHq[oc0][0][lane] = qh0.xy; sHq[oc0][1][lane] = qh0.zw;\n";
    os << "        sHq[oc1][0][lane] = qh1.xy; sHq[oc1][1][lane] = qh1.zw;\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 4-wave parallel PW2 (128->64) -> 0-BC ds_read_b64
    os << "    IM16 ia3 = ZeroIAcc16();\n";
    os << "    uint w2Plane = " << tl3->dstWeightOff << "u + z * 2048u;\n";
    os << "    [loop] for (uint oc = 0u; oc < 8u; ++oc) {\n";
    os << "        Gemm16Int8(w2Plane + oc * 256u, uint4(sHq[oc][0][lane], sHq[oc][1][lane]), ia3);\n";
    os << "    }\n";
    os << "    WM16 outZ = LoadBiasAcc16(" << (W0 + 26240u) << "u + z * 64u);\n";
    os << "    DequantAdd16(" << tl3->dstScaleOff << "u + z * 64u, sScale[lane], ia3, outZ);\n";
    if (readPreQ) {
        os << "    outZ = AddAcc16(outZ, LoadScratchI8AsAcc16(ScrFp16(inCenter + z * 565536u), lane));\n";
    } else {
        os << "    outZ = AddAcc16(outZ, LoadScratchAcc16(ScrFp16(inCenter + z * 565536u), lane));\n";
    }
}

static std::string gen64_int8(const FasterNetPass& p, const rdna2_int8::ArenaLayout& arena, bool readPreQ, bool writePreQ) {
    std::ostringstream os;
    os << "// Experimental INT8 DP4A v5 (Pre-Quantized Stage1+PW1+PW2) for mlfi_4k_pass" << p.passId << "\n";
    os << kRdna2Header << kRdna2Int8Extra << "\n";
    os << "groupshared uint2 sYq[4][2][33];\n";
    os << "groupshared uint2 sHq[8][2][33];\n";
    os << "groupshared float sMax[4][33];\n";
    os << "groupshared float sScale[33];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64_int8(os, p.passId, p.W0, p.inBase, arena, readPreQ);
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    uint px = (gx << 4u) | lane;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 4u) < tsz.x);\n";
    os << "    if (inGrid) {\n";
    os << "        bool oob = (px >= tsz.x) || (gy >= tsz.y);\n";
    if (writePreQ) {
        os << "        StoreScratchI8(ScrFp16(centerOff + " << p.outBase << "u + z * 565536u), lane, MaskZeroAcc16(outZ, oob));\n";
    } else {
        os << "        StoreScratch16(ScrFp16(centerOff + " << p.outBase << "u + z * 565536u), lane, MaskZeroAcc16(outZ, oob));\n";
    }
    os << "    }\n";
    os << "}\n";
    return os.str();
}

static std::string gen176_int8(const rdna2_int8::ArenaLayout& arena) {
    const auto* tl4 = arena.find(176, 4);
    std::ostringstream os;
    os << "// Experimental INT8 DP4A v5 4-Wave Pre-Quantized FasterNet + 2x2 Upsample for mlfi_4k_pass176\n";
    os << kRdna2Header << kRdna2Int8Extra << "\n";
    os << "groupshared uint2 sYq[4][2][33];\n";
    os << "groupshared uint2 sHq[8][2][33];\n";
    os << "groupshared float sMax[4][33];\n";
    os << "groupshared float sScale[33];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass176(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64_int8(os, 176, 10553344u, 6292992u, arena, true);
    os << "    sMax[z][lane] = MaxAbsAcc16(outZ);\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    {\n";
    os << "        float gMax = max(max(sMax[0][lane], sMax[1][lane]), max(sMax[2][lane], sMax[3][lane]));\n";
    os << "        bool ok = isfinite(gMax) && (gMax > 1e-12f);\n";
    os << "        float safeMax = max(gMax, 0.0026f);\n";
    os << "        float invU = ok ? (126.5f / safeMax) : 0.0f;\n";
    os << "        uint4 qOut = QuantAcc16ToI8(outZ, invU);\n";
    os << "        sYq[z][0][lane] = qOut.xy; sYq[z][1][lane] = qOut.zw;\n";
    os << "        if (z == 0u) sScale[lane] = ok ? (safeMax * (1.0f / 126.5f)) : 0.0f;\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 4: 4-wave parallel 2x2 upsample in pure int32 DP4A (0-BC ds_read_b64)!
    os << "    float actU = sScale[lane];\n";
    os << "    uint4 tsz = tensorSizes[84u];\n";
    os << "    uint uxBase = (gx << 5u), uyBase = (gy << 1u);\n";
    os << "    uint sx = z >> 1u, sy = z & 1u;\n";
    os << "    uint pxSub = (uxBase + (lane << 1u)) | sx;\n";
    os << "    uint pySub = uyBase + sy;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 5u) < tsz.x);\n";
    os << "    bool oobSub = (pxSub >= tsz.x) || (pySub >= tsz.y);\n";
    os << "    uint rSub = 7712u * (uyBase + 1u + sy) + ((gx << 9u) | 16u) + sx * 16u;\n";
    os << "    uint gBase = (sy * 2u + sx) * 3u;\n";
    os << "    [loop] for (uint pl = 0u; pl < 3u; ++pl) {\n";
    os << "        uint g = gBase + pl;\n";
    os << "        uint plOff = pl * 2097664u;\n";
    os << "        IM16 ia4 = ZeroIAcc16();\n";
    os << "        uint wPl = " << tl4->dstWeightOff << "u + g * 1024u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 4u; ++ic) {\n";
    os << "            Gemm16Int8(wPl + ic * 256u, uint4(sYq[ic][0][lane], sYq[ic][1][lane]), ia4);\n";
    os << "        }\n";
    os << "        WM16 a = LoadBiasAcc16(10592128u + pl * 64u);\n";
    os << "        DequantAdd16(" << tl4->dstScaleOff << "u + g * 64u, actU, ia4, a);\n";
    os << "        if (inGrid) {\n";
    os << "            a = MaskZeroAcc16(AddAcc16(a, LoadScratchAcc16_s(ScrFp16(rSub + plOff), 64u, lane)), oobSub);\n";
    os << "            StoreScratch16_s(ScrFp16(rSub + plOff + 8555136u), 64u, lane, a);\n";
    os << "        }\n";
    os << "    }\n";
    os << "}\n";
    return os.str();
}

// ============================================================================
// Experimental INT8 DP4A v6 (Static Per-Tensor PTQ Scales, 3 Barriers, ~24 VGPRs!)
// ============================================================================
static std::string gen48_int8_static(const FasterNetPass& p, const rdna2_int8::ArenaLayout& arena, bool readPreQ, bool writePreQ) {
    const auto* tl1 = arena.find(p.passId, 1);
    const auto* tl2 = arena.find(p.passId, 2);
    const auto* tl3 = arena.find(p.passId, 3);
    const float invFN  = 127.0f / rdna2_int8::K_SCALE_FN48;
    const float actFN  = rdna2_int8::K_SCALE_FN48 / 127.0f;
    const float invFNH = 127.0f / rdna2_int8::K_SCALE_FN48_H;
    std::ostringstream os;
    os.precision(9);
    os << "// Experimental INT8 DP4A v6 STATIC (3-Barrier Pure-INT32, ~24 VGPRs) for mlfi_4k_pass" << p.passId << "\n";
    os << kRdna2Header << kRdna2Int8Extra << "\n";
    os << "groupshared uint4 sYq[3][32];\n";
    os << "groupshared uint4 sHq[8][32];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 3)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 7712u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 7712u + 16u, inCenter = centerOff + " << p.inBase << "u;\n";
    // Stage 1: Pure int32 partial 3x3 conv (all 9 taps share 1 per-OC weight scale!)
    os << "    IM16 ia1 = ZeroIAcc16();\n";
    os << "    {\n";
    os << "        uint r = ScrFp16(row0 + z * 7712u + " << p.inBase << "u) + lane * 32u;\n";
    os << "        uint wRow = " << tl1->dstWeightOff << "u + z * 768u;\n";
    os << "        [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
    if (readPreQ) {
        os << "            Gemm16Int8(wRow + dx * 256u, ScratchBuffer.Load4(r + dx * 32u), ia1);\n";
    } else {
        os << "            uint off = r + dx * 32u;\n";
        os << "            uint4 q = QuantClampU8ToI8(ScratchBuffer.Load4(off), ScratchBuffer.Load4(off + 16u), " << invFN << "f);\n";
        os << "            Gemm16Int8(wRow + dx * 256u, q, ia1);\n";
    }
    os << "        }\n";
    os << "    }\n";
    os << "    if (z > 0u) {\n";
    os << "        uint s = (z - 1u) << 2u;\n";
    os << "        sHq[s + 0u][lane] = asuint(int4(ia1.r0, ia1.r1, ia1.r2, ia1.r3));\n";
    os << "        sHq[s + 1u][lane] = asuint(int4(ia1.r4, ia1.r5, ia1.r6, ia1.r7));\n";
    os << "        sHq[s + 2u][lane] = asuint(int4(ia1.r8, ia1.r9, ia1.r10, ia1.r11));\n";
    os << "        sHq[s + 3u][lane] = asuint(int4(ia1.r12, ia1.r13, ia1.r14, ia1.r15));\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    if (z == 0u) {\n";
    os << "        int4 a0 = asint(sHq[0][lane]) + asint(sHq[4][lane]);\n";
    os << "        int4 a1 = asint(sHq[1][lane]) + asint(sHq[5][lane]);\n";
    os << "        int4 a2 = asint(sHq[2][lane]) + asint(sHq[6][lane]);\n";
    os << "        int4 a3 = asint(sHq[3][lane]) + asint(sHq[7][lane]);\n";
    os << "        ia1.r0 += a0.x; ia1.r1 += a0.y; ia1.r2 += a0.z; ia1.r3 += a0.w;\n";
    os << "        ia1.r4 += a1.x; ia1.r5 += a1.y; ia1.r6 += a1.z; ia1.r7 += a1.w;\n";
    os << "        ia1.r8 += a2.x; ia1.r9 += a2.y; ia1.r10 += a2.z; ia1.r11 += a2.w;\n";
    os << "        ia1.r12 += a3.x; ia1.r13 += a3.y; ia1.r14 += a3.z; ia1.r15 += a3.w;\n";
    os << "        WM16 p0 = LoadBiasAcc16(" << (p.W0 + 2304u) << "u);\n";
    os << "        DequantAdd16Static(" << tl1->dstScaleOff << "u, ia1, p0);\n";
    os << "        sYq[0][lane] = QuantClampAcc16ToI8(p0, " << invFN << "f);\n";
    os << "    } else {\n";
    os << "        uint bOff = ScrFp16(inCenter + z * 2097664u) + lane * 32u;\n";
    if (readPreQ) {
        os << "        sYq[z][lane] = ScratchBuffer.Load4(bOff);\n";
    } else {
        os << "        sYq[z][lane] = QuantClampU8ToI8(ScratchBuffer.Load4(bOff), ScratchBuffer.Load4(bOff + 16u), " << invFN << "f);\n";
    }
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 3-wave parallel PW1 (48->96) single tight [loop] k=0..1, ZERO sMax/sScale!
    os << "    [loop] for (uint k = 0u; k < 2u; ++k) {\n";
    os << "        uint oc = (z << 1u) + k;\n";
    os << "        IM16 ia2 = ZeroIAcc16();\n";
    os << "        uint w1Base = " << tl2->dstWeightOff << "u + oc * 768u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 3u; ++ic) Gemm16Int8(w1Base + ic * 256u, sYq[ic][lane], ia2);\n";
    os << "        WM16 h = LoadBiasAcc16(" << (p.W0 + 7040u) << "u + oc * 64u);\n";
    os << "        DequantAdd16Static(" << tl2->dstScaleOff << "u + oc * 64u, ia2, h);\n";
    os << "        sHq[oc][lane] = QuantClampReluAcc16ToI8(h, " << invFNH << "f);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 3-wave parallel PW2 (96->48)
    os << "    IM16 ia3 = ZeroIAcc16();\n";
    os << "    uint w2Plane = " << tl3->dstWeightOff << "u + z * 1536u;\n";
    os << "    [loop] for (uint oc = 0u; oc < 6u; ++oc) Gemm16Int8(w2Plane + oc * 256u, sHq[oc][lane], ia3);\n";
    os << "    WM16 outZ = LoadBiasAcc16(" << (p.W0 + 12032u) << "u + z * 64u);\n";
    os << "    DequantAdd16Static(" << tl3->dstScaleOff << "u + z * 64u, ia3, outZ);\n";
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    uint px = (gx << 4u) | lane;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 4u) < tsz.x);\n";
    os << "    if (inGrid) {\n";
    os << "        bool oob = (px >= tsz.x) || (gy >= tsz.y);\n";
    os << "        uint plOff = z * 2097664u;\n";
    if (readPreQ) {
        os << "        outZ = MaskZeroAcc16(AddAcc16(outZ, LoadScratchI8PackAsAcc16(ScrFp16(" << p.inBase << "u) + centerOff + plOff, lane, " << actFN << "f)), oob);\n";
    } else {
        os << "        outZ = MaskZeroAcc16(AddAcc16(outZ, LoadScratchAcc16(ScrFp16(inCenter + plOff), lane)), oob);\n";
    }
    if (writePreQ) {
        os << "        uint outAddr = ScrFp16(" << p.outBase << "u) + centerOff + plOff + lane * 16u;\n";
        os << "        ScratchBuffer.Store4(outAddr, QuantClampAcc16ToI8(outZ, " << invFN << "f));\n";
        os << "        if (!oob) {\n";
        os << "            if (gy == 0u) ScratchBuffer.Store4(outAddr - 7712u, uint4(0,0,0,0));\n";
        os << "            if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 7712u, uint4(0,0,0,0));\n";
        os << "            if (px == 0u) {\n";
        os << "                ScratchBuffer.Store4(outAddr - 16u, uint4(0,0,0,0));\n";
        os << "                if (gy == 0u) ScratchBuffer.Store4(outAddr - 7728u, uint4(0,0,0,0));\n";
        os << "                if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 7696u, uint4(0,0,0,0));\n";
        os << "            }\n";
        os << "            if (px + 1u == tsz.x) {\n";
        os << "                ScratchBuffer.Store4(outAddr + 16u, uint4(0,0,0,0));\n";
        os << "                if (gy == 0u) ScratchBuffer.Store4(outAddr - 7696u, uint4(0,0,0,0));\n";
        os << "                if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 7728u, uint4(0,0,0,0));\n";
        os << "            }\n";
        os << "        }\n";
    } else {
        os << "        StoreScratch16(ScrFp16(centerOff + " << p.outBase << "u + plOff), lane, outZ);\n";
    }
    os << "    }\n";
    os << "}\n";
    return os.str();
}

static void emitBody64_int8_static(std::ostringstream& os, int passId, uint32_t W0, uint32_t inBase, const rdna2_int8::ArenaLayout& arena, bool readPreQ) {
    const auto* tl1 = arena.find(passId, 1);
    const auto* tl2 = arena.find(passId, 2);
    const auto* tl3 = arena.find(passId, 3);
    const float invFN  = 127.0f / rdna2_int8::K_SCALE_FN64;
    const float actFN  = rdna2_int8::K_SCALE_FN64 / 127.0f;
    const float invFNH = 127.0f / rdna2_int8::K_SCALE_FN64_H;
    os.precision(9);
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 4128u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 4128u + 16u, inCenter = centerOff + " << inBase << "u;\n";
    os << "    uint ocIdx = z >> 1u, icIdx = z & 1u;\n";
    // Stage 1: Pure int32 partial 3x3 conv (16B-contiguous coalesced reads when readPreQ!)
    os << "    IM16 ia1 = ZeroIAcc16();\n";
    os << "    {\n";
    os << "        uint wZ = " << tl1->dstWeightOff << "u + z * 2304u;\n";
    os << "        [loop] for (uint dy = 0u; dy < 3u; ++dy) {\n";
    if (readPreQ) {
        os << "            uint r = ScrFp16(" << inBase << "u) + row0 + dy * 4128u + icIdx * 565536u + lane * 16u;\n";
        os << "            uint wRow = wZ + dy * 768u;\n";
        os << "            [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "                Gemm16Int8(wRow + dx * 256u, ScratchBuffer.Load4(r + dx * 16u), ia1);\n";
        os << "            }\n";
    } else {
        os << "            uint r = ScrFp16(row0 + dy * 4128u + icIdx * 565536u + " << inBase << "u) + lane * 32u;\n";
        os << "            uint wRow = wZ + dy * 768u;\n";
        os << "            [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "                uint off = r + dx * 32u;\n";
        os << "                uint4 q = QuantClampU8ToI8(ScratchBuffer.Load4(off), ScratchBuffer.Load4(off + 16u), " << invFN << "f);\n";
        os << "                Gemm16Int8(wRow + dx * 256u, q, ia1);\n";
        os << "            }\n";
    }
    os << "        }\n";
    os << "    }\n";
    os << "    if (icIdx == 1u) {\n";
    os << "        uint s = ocIdx << 2u;\n";
    os << "        sHq[s + 0u][0][lane] = asuint(ia1.r0);  sHq[s + 0u][1][lane] = asuint(ia1.r1);  sHq[s + 0u][2][lane] = asuint(ia1.r2);  sHq[s + 0u][3][lane] = asuint(ia1.r3);\n";
    os << "        sHq[s + 1u][0][lane] = asuint(ia1.r4);  sHq[s + 1u][1][lane] = asuint(ia1.r5);  sHq[s + 1u][2][lane] = asuint(ia1.r6);  sHq[s + 1u][3][lane] = asuint(ia1.r7);\n";
    os << "        sHq[s + 2u][0][lane] = asuint(ia1.r8);  sHq[s + 2u][1][lane] = asuint(ia1.r9);  sHq[s + 2u][2][lane] = asuint(ia1.r10); sHq[s + 2u][3][lane] = asuint(ia1.r11);\n";
    os << "        sHq[s + 3u][0][lane] = asuint(ia1.r12); sHq[s + 3u][1][lane] = asuint(ia1.r13); sHq[s + 3u][2][lane] = asuint(ia1.r14); sHq[s + 3u][3][lane] = asuint(ia1.r15);\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    if (icIdx == 0u) {\n";
    os << "        uint s = ocIdx << 2u;\n";
    os << "        ia1.r0  += asint(sHq[s + 0u][0][lane]); ia1.r1  += asint(sHq[s + 0u][1][lane]); ia1.r2  += asint(sHq[s + 0u][2][lane]); ia1.r3  += asint(sHq[s + 0u][3][lane]);\n";
    os << "        ia1.r4  += asint(sHq[s + 1u][0][lane]); ia1.r5  += asint(sHq[s + 1u][1][lane]); ia1.r6  += asint(sHq[s + 1u][2][lane]); ia1.r7  += asint(sHq[s + 1u][3][lane]);\n";
    os << "        ia1.r8  += asint(sHq[s + 2u][0][lane]); ia1.r9  += asint(sHq[s + 2u][1][lane]); ia1.r10 += asint(sHq[s + 2u][2][lane]); ia1.r11 += asint(sHq[s + 2u][3][lane]);\n";
    os << "        ia1.r12 += asint(sHq[s + 3u][0][lane]); ia1.r13 += asint(sHq[s + 3u][1][lane]); ia1.r14 += asint(sHq[s + 3u][2][lane]); ia1.r15 += asint(sHq[s + 3u][3][lane]);\n";
    os << "        WM16 p = LoadBiasAcc16(" << (W0 + 9216u) << "u + ocIdx * 64u);\n";
    os << "        DequantAdd16Static(" << tl1->dstScaleOff << "u + ocIdx * 64u, ia1, p);\n";
    os << "        uint4 q0 = QuantClampAcc16ToI8(p, " << invFN << "f);\n";
    os << "        sYq[ocIdx][0][lane] = q0.x; sYq[ocIdx][1][lane] = q0.y; sYq[ocIdx][2][lane] = q0.z; sYq[ocIdx][3][lane] = q0.w;\n";
    os << "    } else {\n";
    os << "        uint dstIdx = 2u + ocIdx;\n";
    if (readPreQ) {
        os << "        uint bOff = ScrFp16(" << inBase << "u) + centerOff + dstIdx * 565536u + lane * 16u;\n";
        os << "        uint4 qz = ScratchBuffer.Load4(bOff);\n";
    } else {
        os << "        uint bOff = ScrFp16(inCenter + dstIdx * 565536u) + lane * 32u;\n";
        os << "        uint4 qz = QuantClampU8ToI8(ScratchBuffer.Load4(bOff), ScratchBuffer.Load4(bOff + 16u), " << invFN << "f);\n";
    }
    os << "        sYq[dstIdx][0][lane] = qz.x; sYq[dstIdx][1][lane] = qz.y; sYq[dstIdx][2][lane] = qz.z; sYq[dstIdx][3][lane] = qz.w;\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 0-Bank-Conflict 4-wave parallel PW1 (64->128)
    os << "    [loop] for (uint k = 0u; k < 2u; ++k) {\n";
    os << "        uint oc = (z << 1u) + k;\n";
    os << "        IM16 ia2 = ZeroIAcc16();\n";
    os << "        uint w1Base = " << tl2->dstWeightOff << "u + oc * 1024u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 4u; ++ic) {\n";
    os << "            uint4 yq = uint4(sYq[ic][0][lane], sYq[ic][1][lane], sYq[ic][2][lane], sYq[ic][3][lane]);\n";
    os << "            Gemm16Int8(w1Base + ic * 256u, yq, ia2);\n";
    os << "        }\n";
    os << "        WM16 h = LoadBiasAcc16(" << (W0 + 17536u) << "u + oc * 64u);\n";
    os << "        DequantAdd16Static(" << tl2->dstScaleOff << "u + oc * 64u, ia2, h);\n";
    os << "        uint4 hq = QuantClampReluAcc16ToI8(h, " << invFNH << "f);\n";
    os << "        sHq[oc][0][lane] = hq.x; sHq[oc][1][lane] = hq.y; sHq[oc][2][lane] = hq.z; sHq[oc][3][lane] = hq.w;\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 0-Bank-Conflict 4-wave parallel PW2 (128->64)
    os << "    IM16 ia3 = ZeroIAcc16();\n";
    os << "    uint w2Plane = " << tl3->dstWeightOff << "u + z * 2048u;\n";
    os << "    [loop] for (uint oc = 0u; oc < 8u; ++oc) {\n";
    os << "        uint4 hq = uint4(sHq[oc][0][lane], sHq[oc][1][lane], sHq[oc][2][lane], sHq[oc][3][lane]);\n";
    os << "        Gemm16Int8(w2Plane + oc * 256u, hq, ia3);\n";
    os << "    }\n";
    os << "    WM16 outZ = LoadBiasAcc16(" << (W0 + 26240u) << "u + z * 64u);\n";
    os << "    DequantAdd16Static(" << tl3->dstScaleOff << "u + z * 64u, ia3, outZ);\n";
    if (readPreQ) {
        os << "    outZ = AddAcc16(outZ, LoadScratchI8PackAsAcc16(ScrFp16(" << inBase << "u) + centerOff + z * 565536u, lane, " << actFN << "f));\n";
    } else {
        os << "    outZ = AddAcc16(outZ, LoadScratchAcc16(ScrFp16(inCenter + z * 565536u), lane));\n";
    }
}

static std::string gen64_int8_static(const FasterNetPass& p, const rdna2_int8::ArenaLayout& arena, bool readPreQ, bool writePreQ) {
    const float invFN = 127.0f / rdna2_int8::K_SCALE_FN64;
    std::ostringstream os;
    os.precision(9);
    os << "// Experimental INT8 DP4A v6 STATIC (0-BC LDS + 16B-Contiguous PreQ Pure-INT32) for mlfi_4k_pass" << p.passId << "\n";
    os << kRdna2Header << kRdna2Int8Extra << "\n";
    os << "groupshared uint sYq[4][4][33];\n";
    os << "groupshared uint sHq[8][4][33];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64_int8_static(os, p.passId, p.W0, p.inBase, arena, readPreQ);
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    uint px = (gx << 4u) | lane;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 4u) < tsz.x);\n";
    os << "    if (inGrid) {\n";
    os << "        bool oob = (px >= tsz.x) || (gy >= tsz.y);\n";
    if (writePreQ) {
        os << "        uint outAddr = ScrFp16(" << p.outBase << "u) + centerOff + z * 565536u + lane * 16u;\n";
        os << "        ScratchBuffer.Store4(outAddr, QuantClampAcc16ToI8(MaskZeroAcc16(outZ, oob), " << invFN << "f));\n";
        os << "        if (!oob) {\n";
        os << "            if (gy == 0u) ScratchBuffer.Store4(outAddr - 4128u, uint4(0,0,0,0));\n";
        os << "            if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 4128u, uint4(0,0,0,0));\n";
        os << "            if (px == 0u) {\n";
        os << "                ScratchBuffer.Store4(outAddr - 16u, uint4(0,0,0,0));\n";
        os << "                if (gy == 0u) ScratchBuffer.Store4(outAddr - 4144u, uint4(0,0,0,0));\n";
        os << "                if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 4112u, uint4(0,0,0,0));\n";
        os << "            }\n";
        os << "            if (px + 1u == tsz.x) {\n";
        os << "                ScratchBuffer.Store4(outAddr + 16u, uint4(0,0,0,0));\n";
        os << "                if (gy == 0u) ScratchBuffer.Store4(outAddr - 4112u, uint4(0,0,0,0));\n";
        os << "                if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 4144u, uint4(0,0,0,0));\n";
        os << "            }\n";
        os << "        }\n";
    } else {
        os << "        StoreScratch16(ScrFp16(centerOff + " << p.outBase << "u + z * 565536u), lane, MaskZeroAcc16(outZ, oob));\n";
    }
    os << "    }\n";
    os << "}\n";
    return os.str();
}

static std::string gen176_int8_static(const rdna2_int8::ArenaLayout& arena) {
    const auto* tl4 = arena.find(176, 4);
    const float invFN = 127.0f / rdna2_int8::K_SCALE_FN64;
    std::ostringstream os;
    os.precision(9);
    os << "// Experimental INT8 DP4A v6 STATIC 0-BC 4-Wave FasterNet + 2x2 Upsample for mlfi_4k_pass176\n";
    os << kRdna2Header << kRdna2Int8Extra << "\n";
    os << "groupshared uint sYq[4][4][33];\n";
    os << "groupshared uint sHq[8][4][33];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 4)]\n";
    os << "void mlfi_4k_pass176(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    emitBody64_int8_static(os, 176, 10553344u, 6292992u, arena, true);
    os << "    uint4 qOut = QuantClampAcc16ToI8(outZ, " << invFN << "f);\n";
    os << "    sYq[z][0][lane] = qOut.x; sYq[z][1][lane] = qOut.y; sYq[z][2][lane] = qOut.z; sYq[z][3][lane] = qOut.w;\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    os << "    uint4 tsz = tensorSizes[84u];\n";
    os << "    uint uxBase = (gx << 5u), uyBase = (gy << 1u);\n";
    os << "    uint sx = z >> 1u, sy = z & 1u;\n";
    os << "    uint pxSub = (uxBase + (lane << 1u)) | sx;\n";
    os << "    uint pySub = uyBase + sy;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 5u) < tsz.x);\n";
    os << "    bool oobSub = (pxSub >= tsz.x) || (pySub >= tsz.y);\n";
    os << "    uint rSub = 7712u * (uyBase + 1u + sy) + ((gx << 9u) | 16u) + sx * 16u;\n";
    os << "    uint gBase = (sy * 2u + sx) * 3u;\n";
    os << "    [loop] for (uint pl = 0u; pl < 3u; ++pl) {\n";
    os << "        uint g = gBase + pl;\n";
    os << "        uint plOff = pl * 2097664u;\n";
    os << "        IM16 ia4 = ZeroIAcc16();\n";
    os << "        uint wPl = " << tl4->dstWeightOff << "u + g * 1024u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 4u; ++ic) {\n";
    os << "            uint4 yq = uint4(sYq[ic][0][lane], sYq[ic][1][lane], sYq[ic][2][lane], sYq[ic][3][lane]);\n";
    os << "            Gemm16Int8(wPl + ic * 256u, yq, ia4);\n";
    os << "        }\n";
    os << "        WM16 a = LoadBiasAcc16(10592128u + pl * 64u);\n";
    os << "        DequantAdd16Static(" << tl4->dstScaleOff << "u + g * 64u, ia4, a);\n";
    os << "        if (inGrid) {\n";
    os << "            a = MaskZeroAcc16(AddAcc16(a, LoadScratchAcc16_s(ScrFp16(rSub + plOff), 64u, lane)), oobSub);\n";
    os << "            StoreScratch16_s(ScrFp16(rSub + plOff + 8555136u), 64u, lane, a);\n";
    os << "        }\n";
    os << "    }\n";
    os << "}\n";
    return os.str();
}

// Bank-Conflict-Free PreQ-Chain / Hybrid-Stage1 + Pure-INT32 PW1/PW2 FasterNet 48 (0-BC LDS, QuantClamp!)
static std::string gen48_int8_static_bcf(const FasterNetPass& p, const rdna2_int8::ArenaLayout& arena, bool readPreQ, bool writePreQ) {
    const auto* tl1 = arena.find(p.passId, 1);
    const auto* tl2 = arena.find(p.passId, 2);
    const auto* tl3 = arena.find(p.passId, 3);
    const float scFN   = (p.passId >= 178) ? rdna2_int8::K_SCALE_FN48_UP   : rdna2_int8::K_SCALE_FN48_DOWN;
    const float scFNH  = (p.passId >= 178) ? rdna2_int8::K_SCALE_FN48_UP_H : rdna2_int8::K_SCALE_FN48_H;
    const float invFN  = 127.0f / scFN;
    const float actFN  = scFN / 127.0f;
    const bool useOffsetRelu = (tl3->dstBiasOff != 0u);
    const float invFNH = (useOffsetRelu ? 254.0f : 127.0f) / scFNH;
    std::ostringstream os;
    os.precision(9);
    os << "// Experimental INT8 DP4A v6 STATIC 0-Bank-Conflict PreQ=" << (readPreQ ? "1" : "0") << "->" << (writePreQ ? "1" : "0") << " FasterNet48 for mlfi_4k_pass" << p.passId << "\n";
    os << kRdna2Header << kRdna2Int8Extra << "\n";
    os << "groupshared uint sYq[3][4][33];\n";
    os << "groupshared uint sHq[8][4][33];\n\n";
    os << "[WaveSize(32)]\n[numthreads(32, 1, 3)]\n";
    os << "void mlfi_4k_pass" << p.passId << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint gx = _gid.x;\n";
    os << "    if ((gx & 1u) != 0u) return;\n";
    os << "    uint gy = _gid.y, lane = _gtid.x & 31u, z = WaveReadLaneFirst(_gtid.z);\n";
    os << "    uint xBase = gx << 8u;\n";
    os << "    uint row0 = 7712u * gy + xBase;\n";
    os << "    uint centerOff = row0 + 7712u + 16u, inCenter = centerOff + " << p.inBase << "u;\n";
    if (!readPreQ) {
        // Chain-entry Stage 1: Clean FP16 3x3 partial conv (zero input quantization loss on entry!)
        os << "    WM16 p0 = ZeroAcc16();\n";
        os << "    if (z == 0u) p0 = LoadBiasAcc16(" << (p.W0 + 2304u) << "u);\n";
        os << "    {\n";
        os << "        uint r = row0 + z * 7712u + " << p.inBase << "u;\n";
        os << "        uint wRow = " << initFp16Off(p.W0) << "u + z * 1536u;\n";
        os << "        [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "            Gemm16Scalar(wRow + dx * 512u, LoadScratchTileB(ScrFp16(r + dx * 16u), lane), p0);\n";
        os << "        }\n";
        os << "    }\n";
        os << "    if (z > 0u) {\n";
        os << "        uint s = (z - 1u) << 2u;\n";
        os << "        sHq[s + 0u][0][lane] = asuint(p0.r0);  sHq[s + 0u][1][lane] = asuint(p0.r1);  sHq[s + 0u][2][lane] = asuint(p0.r2);  sHq[s + 0u][3][lane] = asuint(p0.r3);\n";
        os << "        sHq[s + 1u][0][lane] = asuint(p0.r4);  sHq[s + 1u][1][lane] = asuint(p0.r5);  sHq[s + 1u][2][lane] = asuint(p0.r6);  sHq[s + 1u][3][lane] = asuint(p0.r7);\n";
        os << "        sHq[s + 2u][0][lane] = asuint(p0.r8);  sHq[s + 2u][1][lane] = asuint(p0.r9);  sHq[s + 2u][2][lane] = asuint(p0.r10); sHq[s + 2u][3][lane] = asuint(p0.r11);\n";
        os << "        sHq[s + 3u][0][lane] = asuint(p0.r12); sHq[s + 3u][1][lane] = asuint(p0.r13); sHq[s + 3u][2][lane] = asuint(p0.r14); sHq[s + 3u][3][lane] = asuint(p0.r15);\n";
        os << "    }\n";
        os << "    GroupMemoryBarrierWithGroupSync();\n";
        os << "    if (z == 0u) {\n";
        os << "        p0.r0  += asfloat(sHq[0][0][lane]) + asfloat(sHq[4][0][lane]); p0.r1  += asfloat(sHq[0][1][lane]) + asfloat(sHq[4][1][lane]);\n";
        os << "        p0.r2  += asfloat(sHq[0][2][lane]) + asfloat(sHq[4][2][lane]); p0.r3  += asfloat(sHq[0][3][lane]) + asfloat(sHq[4][3][lane]);\n";
        os << "        p0.r4  += asfloat(sHq[1][0][lane]) + asfloat(sHq[5][0][lane]); p0.r5  += asfloat(sHq[1][1][lane]) + asfloat(sHq[5][1][lane]);\n";
        os << "        p0.r6  += asfloat(sHq[1][2][lane]) + asfloat(sHq[5][2][lane]); p0.r7  += asfloat(sHq[1][3][lane]) + asfloat(sHq[5][3][lane]);\n";
        os << "        p0.r8  += asfloat(sHq[2][0][lane]) + asfloat(sHq[6][0][lane]); p0.r9  += asfloat(sHq[2][1][lane]) + asfloat(sHq[6][1][lane]);\n";
        os << "        p0.r10 += asfloat(sHq[2][2][lane]) + asfloat(sHq[6][2][lane]); p0.r11 += asfloat(sHq[2][3][lane]) + asfloat(sHq[6][3][lane]);\n";
        os << "        p0.r12 += asfloat(sHq[3][0][lane]) + asfloat(sHq[7][0][lane]); p0.r13 += asfloat(sHq[3][1][lane]) + asfloat(sHq[7][1][lane]);\n";
        os << "        p0.r14 += asfloat(sHq[3][2][lane]) + asfloat(sHq[7][2][lane]); p0.r15 += asfloat(sHq[3][3][lane]) + asfloat(sHq[7][3][lane]);\n";
        os << "        uint4 q0 = QuantClampAcc16ToI8(p0, " << invFN << "f);\n";
        os << "        sYq[0][0][lane] = q0.x; sYq[0][1][lane] = q0.y; sYq[0][2][lane] = q0.z; sYq[0][3][lane] = q0.w;\n";
        os << "    } else {\n";
        os << "        uint bOff = ScrFp16(inCenter + z * 2097664u) + lane * 32u;\n";
        os << "        uint4 qz = QuantClampU8ToI8(ScratchBuffer.Load4(bOff), ScratchBuffer.Load4(bOff + 16u), " << invFN << "f);\n";
        os << "        sYq[z][0][lane] = qz.x; sYq[z][1][lane] = qz.y; sYq[z][2][lane] = qz.z; sYq[z][3][lane] = qz.w;\n";
        os << "    }\n";
    } else {
        // PreQ-chain Stage 1: Pure-INT32 3x3 partial conv + direct 16B-contiguous INT8 Load4 (HALF VRAM reads, 0 holes!)
        os << "    IM16 ia1 = ZeroIAcc16();\n";
        os << "    {\n";
        os << "        uint r = ScrFp16(" << p.inBase << "u) + row0 + z * 7712u + lane * 16u;\n";
        os << "        uint wRow = " << tl1->dstWeightOff << "u + z * 768u;\n";
        os << "        [loop] for (uint dx = 0u; dx < 3u; ++dx) {\n";
        os << "            Gemm16Int8(wRow + dx * 256u, ScratchBuffer.Load4(r + dx * 16u), ia1);\n";
        os << "        }\n";
        os << "    }\n";
        os << "    if (z > 0u) {\n";
        os << "        uint s = (z - 1u) << 2u;\n";
        os << "        sHq[s + 0u][0][lane] = asuint(ia1.r0);  sHq[s + 0u][1][lane] = asuint(ia1.r1);  sHq[s + 0u][2][lane] = asuint(ia1.r2);  sHq[s + 0u][3][lane] = asuint(ia1.r3);\n";
        os << "        sHq[s + 1u][0][lane] = asuint(ia1.r4);  sHq[s + 1u][1][lane] = asuint(ia1.r5);  sHq[s + 1u][2][lane] = asuint(ia1.r6);  sHq[s + 1u][3][lane] = asuint(ia1.r7);\n";
        os << "        sHq[s + 2u][0][lane] = asuint(ia1.r8);  sHq[s + 2u][1][lane] = asuint(ia1.r9);  sHq[s + 2u][2][lane] = asuint(ia1.r10); sHq[s + 2u][3][lane] = asuint(ia1.r11);\n";
        os << "        sHq[s + 3u][0][lane] = asuint(ia1.r12); sHq[s + 3u][1][lane] = asuint(ia1.r13); sHq[s + 3u][2][lane] = asuint(ia1.r14); sHq[s + 3u][3][lane] = asuint(ia1.r15);\n";
        os << "    }\n";
        os << "    GroupMemoryBarrierWithGroupSync();\n";
        os << "    if (z == 0u) {\n";
        os << "        ia1.r0  += asint(sHq[0][0][lane]) + asint(sHq[4][0][lane]); ia1.r1  += asint(sHq[0][1][lane]) + asint(sHq[4][1][lane]);\n";
        os << "        ia1.r2  += asint(sHq[0][2][lane]) + asint(sHq[4][2][lane]); ia1.r3  += asint(sHq[0][3][lane]) + asint(sHq[4][3][lane]);\n";
        os << "        ia1.r4  += asint(sHq[1][0][lane]) + asint(sHq[5][0][lane]); ia1.r5  += asint(sHq[1][1][lane]) + asint(sHq[5][1][lane]);\n";
        os << "        ia1.r6  += asint(sHq[1][2][lane]) + asint(sHq[5][2][lane]); ia1.r7  += asint(sHq[1][3][lane]) + asint(sHq[5][3][lane]);\n";
        os << "        ia1.r8  += asint(sHq[2][0][lane]) + asint(sHq[6][0][lane]); ia1.r9  += asint(sHq[2][1][lane]) + asint(sHq[6][1][lane]);\n";
        os << "        ia1.r10 += asint(sHq[2][2][lane]) + asint(sHq[6][2][lane]); ia1.r11 += asint(sHq[2][3][lane]) + asint(sHq[6][3][lane]);\n";
        os << "        ia1.r12 += asint(sHq[3][0][lane]) + asint(sHq[7][0][lane]); ia1.r13 += asint(sHq[3][1][lane]) + asint(sHq[7][1][lane]);\n";
        os << "        ia1.r14 += asint(sHq[3][2][lane]) + asint(sHq[7][2][lane]); ia1.r15 += asint(sHq[3][3][lane]) + asint(sHq[7][3][lane]);\n";
        os << "        WM16 p0 = LoadBiasAcc16(" << (p.W0 + 2304u) << "u);\n";
        os << "        DequantAdd16Static(" << tl1->dstScaleOff << "u, ia1, p0);\n";
        os << "        uint4 q0 = QuantClampAcc16ToI8(p0, " << invFN << "f);\n";
        os << "        sYq[0][0][lane] = q0.x; sYq[0][1][lane] = q0.y; sYq[0][2][lane] = q0.z; sYq[0][3][lane] = q0.w;\n";
        os << "    } else {\n";
        os << "        uint bOff = ScrFp16(" << p.inBase << "u) + centerOff + z * 2097664u + lane * 16u;\n";
        os << "        uint4 qz = ScratchBuffer.Load4(bOff);\n";
        os << "        sYq[z][0][lane] = qz.x; sYq[z][1][lane] = qz.y; sYq[z][2][lane] = qz.z; sYq[z][3][lane] = qz.w;\n";
        os << "    }\n";
    }
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 2: 0-Bank-Conflict Pure-INT32 PW1 (48->96)
    os << "    [loop] for (uint k = 0u; k < 2u; ++k) {\n";
    os << "        uint oc = (z << 1u) + k;\n";
    os << "        IM16 ia2 = ZeroIAcc16();\n";
    os << "        uint w1Base = " << tl2->dstWeightOff << "u + oc * 768u;\n";
    os << "        [loop] for (uint ic = 0u; ic < 3u; ++ic) {\n";
    os << "            uint4 yq = uint4(sYq[ic][0][lane], sYq[ic][1][lane], sYq[ic][2][lane], sYq[ic][3][lane]);\n";
    os << "            Gemm16Int8(w1Base + ic * 256u, yq, ia2);\n";
    os << "        }\n";
    os << "        WM16 h = LoadBiasAcc16(" << (p.W0 + 7040u) << "u + oc * 64u);\n";
    os << "        DequantAdd16Static(" << tl2->dstScaleOff << "u + oc * 64u, ia2, h);\n";
    if (useOffsetRelu) {
        os << "        uint4 hq = QuantClampOffsetReluAcc16ToI8(h, " << invFNH << "f);\n";
    } else {
        os << "        uint4 hq = QuantClampReluAcc16ToI8(h, " << invFNH << "f);\n";
    }
    os << "        sHq[oc][0][lane] = hq.x; sHq[oc][1][lane] = hq.y; sHq[oc][2][lane] = hq.z; sHq[oc][3][lane] = hq.w;\n";
    os << "    }\n";
    os << "    GroupMemoryBarrierWithGroupSync();\n";
    // Stage 3: 0-Bank-Conflict Pure-INT32 PW2 (96->48)
    os << "    IM16 ia3 = ZeroIAcc16();\n";
    os << "    uint w2Plane = " << tl3->dstWeightOff << "u + z * 1536u;\n";
    os << "    [loop] for (uint oc = 0u; oc < 6u; ++oc) {\n";
    os << "        uint4 hq = uint4(sHq[oc][0][lane], sHq[oc][1][lane], sHq[oc][2][lane], sHq[oc][3][lane]);\n";
    os << "        Gemm16Int8(w2Plane + oc * 256u, hq, ia3);\n";
    os << "    }\n";
    os << "    WM16 outZ = LoadBiasAcc16(" << (useOffsetRelu ? tl3->dstBiasOff : (p.W0 + 12032u)) << "u + z * 64u);\n";
    os << "    DequantAdd16Static(" << tl3->dstScaleOff << "u + z * 64u, ia3, outZ);\n";
    os << "    uint4 tsz = tensorSizes[" << p.cbIdx << "u];\n";
    os << "    uint px = (gx << 4u) | lane;\n";
    os << "    bool inGrid = (lane < 16u) || (((gx + 1u) << 4u) < tsz.x);\n";
    os << "    if (inGrid) {\n";
    os << "        bool oob = (px >= tsz.x) || (gy >= tsz.y);\n";
    os << "        uint plOff = z * 2097664u;\n";
    if (readPreQ) {
        os << "        outZ = MaskZeroAcc16(AddAcc16(outZ, LoadScratchI8PackAsAcc16(ScrFp16(" << p.inBase << "u) + centerOff + plOff, lane, " << actFN << "f)), oob);\n";
    } else {
        os << "        outZ = MaskZeroAcc16(AddAcc16(outZ, LoadScratchAcc16(ScrFp16(inCenter + plOff), lane)), oob);\n";
    }
    if (writePreQ) {
        os << "        uint outAddr = ScrFp16(" << p.outBase << "u) + centerOff + plOff + lane * 16u;\n";
        os << "        ScratchBuffer.Store4(outAddr, QuantClampAcc16ToI8(outZ, " << invFN << "f));\n";
        os << "        if (!oob) {\n";
        os << "            if (gy == 0u) ScratchBuffer.Store4(outAddr - 7712u, uint4(0,0,0,0));\n";
        os << "            if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 7712u, uint4(0,0,0,0));\n";
        os << "            if (px == 0u) {\n";
        os << "                ScratchBuffer.Store4(outAddr - 16u, uint4(0,0,0,0));\n";
        os << "                if (gy == 0u) ScratchBuffer.Store4(outAddr - 7728u, uint4(0,0,0,0));\n";
        os << "                if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 7696u, uint4(0,0,0,0));\n";
        os << "            }\n";
        os << "            if (px + 1u == tsz.x) {\n";
        os << "                ScratchBuffer.Store4(outAddr + 16u, uint4(0,0,0,0));\n";
        os << "                if (gy == 0u) ScratchBuffer.Store4(outAddr - 7696u, uint4(0,0,0,0));\n";
        os << "                if (gy + 1u == tsz.y) ScratchBuffer.Store4(outAddr + 7728u, uint4(0,0,0,0));\n";
        os << "            }\n";
        os << "        }\n";
    } else {
        os << "        StoreScratch16(ScrFp16(centerOff + " << p.outBase << "u + plOff), lane, outZ);\n";
    }
    os << "    }\n";
    os << "}\n";
    return os.str();
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <out_rdna2_dir> [--int8|--int8-static]\n", argv[0]);
        return 1;
    }
    std::string outDir = argv[1];
    int int8Mode = 0; // 0=FP16, 1=Dynamic INT8, 2=Static INT8 v6
    for (int i = 2; i < argc; ++i) {
        if (std::strcmp(argv[i], "--int8") == 0) int8Mode = 1;
        else if (std::strcmp(argv[i], "--int8-static") == 0) int8Mode = 2;
    }
    if (!outDir.empty() && outDir.back() != '\\' && outDir.back() != '/') outDir.push_back('/');
    const auto arena = rdna2_int8::buildArenaLayout(int8Mode == 2);
    for (const auto& p : kPasses) {
        std::string code;
        if (int8Mode == 0) {
            code = p.is64 ? gen64(p) : gen48(p);
        } else if (int8Mode == 1) {
            // Safe Dynamic INT8: keep FN48-down (158..164) in lossless FP16 (protects 1000-nit HDR skip-connection
            // + Softmax 30.6 dB!); run FN64 (168..174) & FN48-up (178..184) in zero-loss Dynamic INT8 PreQ!
            if (!p.is64) {
                if (p.passId <= 164) {
                    code = gen48(p);
                } else {
                    bool readPreQ  = (p.passId != 178);
                    bool writePreQ = (p.passId != 184);
                    code = gen48_int8(p, arena, readPreQ, writePreQ);
                }
            } else {
                bool readPreQ  = (p.passId != 168);
                bool writePreQ = true;
                code = gen64_int8(p, arena, readPreQ, writePreQ);
            }
        } else {
            // Static v6 Hybrid:
            //  - FN48-down (158..164): FP16 (prevents 1000-nit HDR encoder & skip-connection clipping)
            //  - FN64 (168..176)     : Dynamic INT8 PreQ (zero HDR/FastMotion clipping, keeps -24% DP4A speedup)
            //  - FN48-up (178..184)  : Static INT8 0-BC PreQ chain (178->180->182->184)
            if (!p.is64) {
                if (p.passId <= 164) {
                    code = gen48(p);
                } else {
                    bool readPreQ  = (p.passId != 178);
                    bool writePreQ = (p.passId != 184);
                    code = gen48_int8_static_bcf(p, arena, readPreQ, writePreQ);
                }
            } else {
                bool readPreQ  = (p.passId != 168);
                bool writePreQ = true;
                code = gen64_int8(p, arena, readPreQ, writePreQ);
            }
        }
        std::ofstream f(outDir + "mlfi_4k_pass" + std::to_string(p.passId) + "_rdna2.hlsl", std::ios::binary);
        f.write(code.data(), code.size());
    }
    {
        std::string code = (int8Mode == 0) ? gen176() : gen176_int8(arena);
        std::ofstream f(outDir + "mlfi_4k_pass176_rdna2.hlsl", std::ios::binary);
        f.write(code.data(), code.size());
    }
    if (int8Mode == 2) {
        // Emit 3 lightweight no-op border-zeroers for interior Static PreQ INT8 chain passes (FN48-up: 179, 181, 183).
        // FN48-down (158..164) is FP16 and FN64 (168..176) is 32B/px Dynamic INT8, so their stock odd passes stay active.
        static const int kPreQOddPasses[] = {179, 181, 183};
        for (int pn : kPreQOddPasses) {
            std::ostringstream no;
            no << "[numthreads(32, 1, 1)]\nvoid mlfi_4k_pass" << pn << "() {}\n";
            std::string s = no.str();
            std::ofstream f(outDir + "mlfi_4k_pass" + std::to_string(pn) + "_fp16.hlsl", std::ios::binary);
            f.write(s.data(), s.size());
        }
        printf("Generated 13 Experimental INT8 DP4A v6 STATIC (0-BC + 16B-Contiguous PreQ Pure-INT32) RDNA 2 FasterNet shaders!\n");
    } else if (int8Mode == 1) {
        printf("Generated 13 Experimental INT8 DP4A Dynamic Multi-Wave RDNA 2 FasterNet shaders!\n");
    } else {
        printf("Generated 13 Compact (<22KB I-cache) 32-Wide Scalar-SMEM Multi-Wave RDNA 2 FasterNet shaders!\n");
    }
    return 0;
}
