// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <sstream>
#include <algorithm>
#include <queue>
#include <functional>

namespace {

static const uint32_t SCRATCH_FP16_BASE = 58397248u;
static const uint32_t INIT_FP8_START    = 10385664u;
static const uint32_t INIT_FP16_BASE    = 10657152u;

struct Inst {
    std::string raw, lhs, op, rest;
    bool skip = false;
    uint32_t amdOp = 0;
    std::string amdArg0, amdArg1;
    std::string rawRes, rawAddr;
    std::string ldsPtr, ldsSym;
    bool isWaveLoadFP8 = false;
    bool isWaveStoreFP8 = false;
    std::string waveResKind;
    // Lowered SWM action attached to execution instruction (0x51.. / 0x52..2A/2E / 0x50002633)
    std::string swmCode;
    std::string swmOutPrefix; // temp struct name for 0x52 outputs
};

struct Block {
    int id = 0;
    std::vector<Inst> insts;
    std::vector<int> succs;
    std::string brCond;
    int brTrue = -1, brFalse = -1;
    bool isRet = false;
    bool isWaveLenLoop = false;
};

struct PhiInfo {
    std::string lhs, ty;
    std::map<int, std::string> incoming;
};

static std::string trim(const std::string& s) {
    size_t a = 0; while (a < s.size() && (s[a]==' '||s[a]=='\t'||s[a]=='\r'||s[a]=='\n')) a++;
    size_t b = s.size(); while (b > a && (s[b-1]==' '||s[b-1]=='\t'||s[b-1]=='\r'||s[b-1]=='\n')) b--;
    return s.substr(a, b - a);
}
static std::string stripComment(const std::string& s) {
    auto p = s.find("  ;");
    return (p != std::string::npos) ? trim(s.substr(0, p)) : trim(s);
}
static std::vector<std::string> splitArgs(const std::string& s) {
    std::vector<std::string> out;
    int depth = 0; size_t start = 0;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i]=='('||s[i]=='{'||s[i]=='[') depth++;
        else if (s[i]==')'||s[i]=='}'||s[i]==']') depth--;
        else if (s[i]==',' && depth==0) { out.push_back(trim(s.substr(start, i-start))); start = i+1; }
    }
    if (start < s.size()) out.push_back(trim(s.substr(start)));
    return out;
}
static std::string stripType(const std::string& arg) {
    std::string a = trim(arg);
    auto sp = a.rfind(' ');
    return (sp == std::string::npos) ? a : trim(a.substr(sp + 1));
}
static std::string valExpr(const std::string& tok, const std::map<std::string, std::string>& varTypes) {
    std::string t = trim(tok);
    if (t == "undef") return "0u";
    if (t == "true") return "true";
    if (t == "false") return "false";
    if (!t.empty() && t[0] == '%') {
        std::string num = t.substr(1);
        auto it = varTypes.find(t);
        if (it != varTypes.end() && it->second == "f32") return "f" + num;
        if (it != varTypes.end() && it->second == "i1")  return "b" + num;
        return "v" + num;
    }
    if (t.find("0xH") == 0) {
        uint32_t hbits = (uint32_t)strtoul(t.c_str() + 3, nullptr, 16);
        char b[64]; snprintf(b, sizeof(b), "f16tof32(0x%04Xu)", hbits);
        return b;
    }
    if (t.find('.') != std::string::npos || t.find('e') != std::string::npos || t.find("0x") == 0) {
        if (t.find("0x") == 0) {
            uint64_t bits = strtoull(t.c_str(), nullptr, 16);
            double d; memcpy(&d, &bits, 8);
            char b[64]; snprintf(b, sizeof(b), "%.9ef", (float)d);
            return b;
        }
        return t + "f";
    }
    int64_t v = strtoll(t.c_str(), nullptr, 10);
    if (v < 0) { char b[64]; snprintf(b, sizeof(b), "0x%08Xu", (uint32_t)(int32_t)v); return b; }
    char b[64]; snprintf(b, sizeof(b), "%uu", (uint32_t)v); return b;
}

static int regIdxFromSubOp(uint32_t op) {
    // 0xXX0000..03 -> 0..3, 0xXX0010..13 -> 4..7
    uint32_t sub = (op >> 8) & 0xFFu;
    switch (sub) {
        case 0x00: return 0; case 0x01: return 1; case 0x02: return 2; case 0x03: return 3;
        case 0x10: return 4; case 0x11: return 5; case 0x12: return 6; case 0x13: return 7;
        default: return -1;
    }
}
static int pairIdxFromSubOp(uint32_t op) {
    // 0xXX0000 -> (0,1), 0xXX0001 -> (2,3), 0xXX0010 -> (4,5), 0xXX0011 -> (6,7)
    uint32_t sub = (op >> 8) & 0xFFu;
    switch (sub) {
        case 0x00: return 0; case 0x01: return 2; case 0x10: return 4; case 0x11: return 6;
        default: return -1;
    }
}

static const char* kSwmHeader = R"HLSL(struct SWM {
    uint r0, r1, r2, r3, r4, r5, r6, r7;
};

SWM SwmMake(uint r0, uint r1, uint r2, uint r3, uint r4, uint r5, uint r6, uint r7) {
    SWM m; m.r0=r0; m.r1=r1; m.r2=r2; m.r3=r3; m.r4=r4; m.r5=r5; m.r6=r6; m.r7=r7; return m;
}

SWM SwmFill(uint val) {
    return SwmMake(val, val, val, val, val, val, val, val);
}

SWM SwmLoadA_Init(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 16u;
    uint4 v = InitializerBuffer.Load4(addr);
    return SwmMake(v.x, v.y, v.z, v.w, 0u, 0u, 0u, 0u);
}

SWM SwmLoadA_Scr(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 16u;
    uint4 v = ScratchBuffer.Load4(addr);
    return SwmMake(v.x, v.y, v.z, v.w, 0u, 0u, 0u, 0u);
}

SWM SwmLoadB_Init(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 16u;
    uint4 v = InitializerBuffer.Load4(addr);
    return SwmMake(v.x, v.y, v.z, v.w, 0u, 0u, 0u, 0u);
}

SWM SwmLoadB_Scr(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 16u;
    uint4 v = ScratchBuffer.Load4(addr);
    return SwmMake(v.x, v.y, v.z, v.w, 0u, 0u, 0u, 0u);
}

SWM SwmLoadBias_Init(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 32u;
    uint4 lo = InitializerBuffer.Load4(addr);
    uint4 hi = InitializerBuffer.Load4(addr + 16u);
    return SwmMake(lo.x, lo.y, lo.z, lo.w, hi.x, hi.y, hi.z, hi.w);
}

SWM SwmLoadBias_Scr(uint byteOff, uint stride, uint lane) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 32u;
    uint4 lo = ScratchBuffer.Load4(addr);
    uint4 hi = ScratchBuffer.Load4(addr + 16u);
    return SwmMake(lo.x, lo.y, lo.z, lo.w, hi.x, hi.y, hi.z, hi.w);
}

void SwmStoreB_Scr(uint byteOff, uint stride, uint lane, SWM b) {
    uint addr = byteOff + (lane & 15u) * stride + (lane >> 4u) * 16u;
    ScratchBuffer.Store4(addr, uint4(b.r0, b.r1, b.r2, b.r3));
}

SWM SwmAccToB(SWM c) {
    uint p0 = f32tof16(asfloat(c.r0)) | (f32tof16(asfloat(c.r1)) << 16u);
    uint p1 = f32tof16(asfloat(c.r2)) | (f32tof16(asfloat(c.r3)) << 16u);
    uint p2 = f32tof16(asfloat(c.r4)) | (f32tof16(asfloat(c.r5)) << 16u);
    uint p3 = f32tof16(asfloat(c.r6)) | (f32tof16(asfloat(c.r7)) << 16u);
    return SwmMake(p0, p1, p2, p3, 0u, 0u, 0u, 0u);
}

SWM SwmBToAcc(SWM b) {
    return SwmMake(
        asuint(f16tof32(b.r0)),        asuint(f16tof32(b.r0 >> 16u)),
        asuint(f16tof32(b.r1)),        asuint(f16tof32(b.r1 >> 16u)),
        asuint(f16tof32(b.r2)),        asuint(f16tof32(b.r2 >> 16u)),
        asuint(f16tof32(b.r3)),        asuint(f16tof32(b.r3 >> 16u)));
}

SWM SwmAddAcc(SWM a, SWM b) {
    return SwmMake(
        asuint(asfloat(a.r0) + asfloat(b.r0)), asuint(asfloat(a.r1) + asfloat(b.r1)),
        asuint(asfloat(a.r2) + asfloat(b.r2)), asuint(asfloat(a.r3) + asfloat(b.r3)),
        asuint(asfloat(a.r4) + asfloat(b.r4)), asuint(asfloat(a.r5) + asfloat(b.r5)),
        asuint(asfloat(a.r6) + asfloat(b.r6)), asuint(asfloat(a.r7) + asfloat(b.r7)));
}

uint SwmGetElem(SWM m, uint idx) {
    if (idx == 0u) return m.r0;
    if (idx == 1u) return m.r1;
    if (idx == 2u) return m.r2;
    if (idx == 3u) return m.r3;
    if (idx == 4u) return m.r4;
    if (idx == 5u) return m.r5;
    if (idx == 6u) return m.r6;
    return m.r7;
}

SWM SwmSetElem(SWM m, uint idx, uint val) {
    if (idx == 0u) m.r0 = val;
    else if (idx == 1u) m.r1 = val;
    else if (idx == 2u) m.r2 = val;
    else if (idx == 3u) m.r3 = val;
    else if (idx == 4u) m.r4 = val;
    else if (idx == 5u) m.r5 = val;
    else if (idx == 6u) m.r6 = val;
    else m.r7 = val;
    return m;
}

float16_t2 SwmUnpackH2(uint u) {
    return float16_t2(asfloat16(uint16_t(u & 0xFFFFu)), asfloat16(uint16_t(u >> 16u)));
}

float SwmDot16H2(uint4 aLo, uint4 aHi,
                 float16_t2 b0, float16_t2 b1, float16_t2 b2, float16_t2 b3,
                 float16_t2 b4, float16_t2 b5, float16_t2 b6, float16_t2 b7) {
    float16_t2 acc = float16_t2(0.0h, 0.0h);
    acc = mad(SwmUnpackH2(aLo.x), b0, acc);
    acc = mad(SwmUnpackH2(aLo.y), b1, acc);
    acc = mad(SwmUnpackH2(aLo.z), b2, acc);
    acc = mad(SwmUnpackH2(aLo.w), b3, acc);
    acc = mad(SwmUnpackH2(aHi.x), b4, acc);
    acc = mad(SwmUnpackH2(aHi.y), b5, acc);
    acc = mad(SwmUnpackH2(aHi.z), b6, acc);
    acc = mad(SwmUnpackH2(aHi.w), b7, acc);
    return float(acc.x) + float(acc.y);
}

SWM SwmMulAccum(SWM aM, SWM bM, SWM c, uint lane, uint wbase) {
    uint col = lane & 15u;
    uint mBase = (lane >> 4u) * 8u;
    uint4 a = uint4(aM.r0, aM.r1, aM.r2, aM.r3);
    uint4 b = uint4(bM.r0, bM.r1, bM.r2, bM.r3);
    uint4 bLo = WaveReadLaneAt(b, wbase + col);
    uint4 bHi = WaveReadLaneAt(b, wbase + 16u + col);
    float16_t2 b0 = SwmUnpackH2(bLo.x); float16_t2 b1 = SwmUnpackH2(bLo.y);
    float16_t2 b2 = SwmUnpackH2(bLo.z); float16_t2 b3 = SwmUnpackH2(bLo.w);
    float16_t2 b4 = SwmUnpackH2(bHi.x); float16_t2 b5 = SwmUnpackH2(bHi.y);
    float16_t2 b6 = SwmUnpackH2(bHi.z); float16_t2 b7 = SwmUnpackH2(bHi.w);

#ifdef SWM_COMPACT_LOOP
    SWM o = c;
    [loop] for (uint r = 0u; r < 8u; ++r) {
        uint4 aLo = WaveReadLaneAt(a, wbase + mBase + r);
        uint4 aHi = WaveReadLaneAt(a, wbase + 16u + mBase + r);
        float s = asfloat(SwmGetElem(o, r)) + SwmDot16H2(aLo, aHi, b0, b1, b2, b3, b4, b5, b6, b7);
        o = SwmSetElem(o, r, asuint(s));
    }
    return o;
#else
    float s0 = asfloat(c.r0) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 0u), WaveReadLaneAt(a, wbase + 16u + mBase + 0u), b0, b1, b2, b3, b4, b5, b6, b7);
    float s1 = asfloat(c.r1) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 1u), WaveReadLaneAt(a, wbase + 16u + mBase + 1u), b0, b1, b2, b3, b4, b5, b6, b7);
    float s2 = asfloat(c.r2) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 2u), WaveReadLaneAt(a, wbase + 16u + mBase + 2u), b0, b1, b2, b3, b4, b5, b6, b7);
    float s3 = asfloat(c.r3) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 3u), WaveReadLaneAt(a, wbase + 16u + mBase + 3u), b0, b1, b2, b3, b4, b5, b6, b7);
    float s4 = asfloat(c.r4) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 4u), WaveReadLaneAt(a, wbase + 16u + mBase + 4u), b0, b1, b2, b3, b4, b5, b6, b7);
    float s5 = asfloat(c.r5) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 5u), WaveReadLaneAt(a, wbase + 16u + mBase + 5u), b0, b1, b2, b3, b4, b5, b6, b7);
    float s6 = asfloat(c.r6) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 6u), WaveReadLaneAt(a, wbase + 16u + mBase + 6u), b0, b1, b2, b3, b4, b5, b6, b7);
    float s7 = asfloat(c.r7) + SwmDot16H2(WaveReadLaneAt(a, wbase + mBase + 7u), WaveReadLaneAt(a, wbase + 16u + mBase + 7u), b0, b1, b2, b3, b4, b5, b6, b7);
    return SwmMake(asuint(s0), asuint(s1), asuint(s2), asuint(s3), asuint(s4), asuint(s5), asuint(s6), asuint(s7));
#endif
}
)HLSL";

struct BSet {
    std::vector<uint64_t> w;
    BSet() = default;
    explicit BSet(int n) : w((n + 63) / 64, 0ULL) {}
    void setAll(int n) {
        w.assign((n + 63) / 64, ~0ULL);
        if (n % 64) w.back() = (1ULL << (n % 64)) - 1ULL;
    }
    void set(int b) { w[b >> 6] |= (1ULL << (b & 63)); }
    bool test(int b) const { return (w[b >> 6] >> (b & 63)) & 1ULL; }
    bool operator!=(const BSet& o) const { return w != o.w; }
    BSet operator&(const BSet& o) const {
        BSet r; r.w.resize(w.size());
        for (size_t i = 0; i < w.size(); i++) r.w[i] = w[i] & o.w[i];
        return r;
    }
};

static bool transpileOne(int pn, const char* inPath, const char* outPath) {
    FILE* f = fopen(inPath, "r");
    if (!f) return false;

    std::vector<Block> blocks;
    std::map<int, int> idToIdx;
    bool inFn = false, hasInit = false;
    int ntX = 32, ntY = 1, ntZ = 1;
    std::string gsName;
    int gsSize = 0;
    char lineBuf[8192];

    while (fgets(lineBuf, sizeof(lineBuf), f)) {
        std::string raw(lineBuf);
        if (raw.find("InitializerBuffer") != std::string::npos) hasInit = true;
        if (raw.find("addrspace(3) global [") != std::string::npos) {
            auto lb = raw.find('['), sp = raw.find(" x ", lb);
            if (lb != std::string::npos && sp != std::string::npos) {
                gsSize = atoi(raw.c_str() + lb + 1);
                gsName = (raw.find("STORE_OUT") != std::string::npos) ? "STORE_OUT" : "tempLDS";
            }
        }
        // Check numthreads metadata: !{i32 32, i32 1, i32 4}
        if (raw.find("!{i32 32, i32 ") != std::string::npos) {
            int x=32,y=1,z=1;
            auto p = raw.find("!{i32 ");
            if (sscanf(raw.c_str() + p, "!{i32 %d, i32 %d, i32 %d}", &x, &y, &z) == 3) {
                if (x == 32 && y >= 1 && y <= 16 && z >= 1 && z <= 16) { ntX = x; ntY = y; ntZ = z; }
            }
        }
        std::string t = trim(raw);
        if (t.rfind("define void @mlfi_4k_", 0) == 0) {
            inFn = true;
            Block b; b.id = 0; idToIdx[0] = 0; blocks.push_back(b);
            continue;
        }
        if (inFn && t == "}") { inFn = false; continue; }
        if (!inFn) continue;
        if (t.rfind("; <label>:", 0) == 0) {
            Block b; b.id = atoi(t.c_str() + 10);
            idToIdx[b.id] = (int)blocks.size();
            blocks.push_back(b);
            continue;
        }
        if (t.empty() || t[0] == ';') continue;
        std::string clean = stripComment(t);
        Inst ins; ins.raw = clean;
        if (clean[0] == '%') {
            auto eq = clean.find(" = ");
            ins.lhs = clean.substr(0, eq);
            std::string rhs = clean.substr(eq + 3);
            auto sp = rhs.find(' ');
            ins.op = (sp == std::string::npos) ? rhs : rhs.substr(0, sp);
            ins.rest = (sp == std::string::npos) ? "" : trim(rhs.substr(sp + 1));
        } else {
            auto sp = clean.find(' ');
            ins.op = (sp == std::string::npos) ? clean : clean.substr(0, sp);
            ins.rest = (sp == std::string::npos) ? "" : trim(clean.substr(sp + 1));
        }
        blocks.back().insts.push_back(ins);
    }
    fclose(f);

    std::map<std::string, std::string> handleKind, varTypes;
    std::map<std::string, int> allocas;
    std::map<std::string, std::pair<std::string, std::string>> gepMap; // ptr -> {baseSym, idxExpr}
    std::map<int, std::vector<PhiInfo>> blockPhis;

    for (auto& blk : blocks) {
        for (auto& ins : blk.insts) {
            if (ins.op == "alloca") {
                allocas[ins.lhs] = atoi(ins.rest.c_str() + ins.rest.find('[') + 1);
                varTypes[ins.lhs] = "ptr";
            } else if (ins.op == "getelementptr") {
                auto args = splitArgs(ins.rest);
                std::string base = stripType(args[1]);
                std::string idx  = stripType(args[3]);
                if (base.find("@") != std::string::npos) {
                    gepMap[ins.lhs] = {gsName, idx};
                } else {
                    gepMap[ins.lhs] = {base, idx};
                }
                varTypes[ins.lhs] = "ptr";
            } else if (ins.op == "icmp" || ins.op == "fcmp") {
                varTypes[ins.lhs] = "i1";
            } else if (ins.op == "fadd" || ins.op == "fsub" || ins.op == "fmul" || ins.op == "fdiv" || ins.op == "fptrunc" || ins.op == "fpext") {
                varTypes[ins.lhs] = "f32";
            } else if (ins.op == "select") {
                auto args = splitArgs(ins.rest);
                if (args[1].rfind("float ", 0) == 0 || args[1].rfind("half ", 0) == 0) varTypes[ins.lhs] = "f32";
                else if (args[1].rfind("i1 ", 0) == 0) varTypes[ins.lhs] = "i1";
                else varTypes[ins.lhs] = "i32";
            } else if (ins.op == "bitcast") {
                if (ins.rest.find(" to float") != std::string::npos) varTypes[ins.lhs] = "f32";
                else if (ins.rest.find(" to i32") != std::string::npos) varTypes[ins.lhs] = "i32";
                else { ins.skip = true; varTypes[ins.lhs] = "ptr"; }
            } else if (ins.op == "phi") {
                if (ins.rest.rfind("float ", 0) == 0 || ins.rest.rfind("half ", 0) == 0) varTypes[ins.lhs] = "f32";
                else if (ins.rest.rfind("i1 ", 0) == 0) varTypes[ins.lhs] = "i1";
                else varTypes[ins.lhs] = "i32";
                PhiInfo pi; pi.lhs = ins.lhs; pi.ty = varTypes[ins.lhs];
                size_t p = 0;
                while ((p = ins.rest.find('[', p)) != std::string::npos) {
                    auto rb = ins.rest.find(']', p);
                    std::string in = ins.rest.substr(p + 1, rb - p - 1);
                    auto cm = in.find(',');
                    pi.incoming[atoi(trim(in.substr(cm + 1)).c_str() + 1)] = trim(in.substr(0, cm));
                    p = rb + 1;
                }
                blockPhis[blk.id].push_back(pi);
            } else if (ins.op == "or" || ins.op == "and") {
                varTypes[ins.lhs] = (ins.rest.rfind("i1 ", 0) == 0) ? "i1" : "i32";
            } else if (ins.op == "atomicrmw") {
                varTypes[ins.lhs] = "i32";
            } else if (ins.op == "ret") {
                blk.isRet = true;
            } else if (ins.op == "br") {
                if (ins.rest.rfind("label ", 0) == 0) {
                    int tgt = atoi(ins.rest.c_str() + 7);
                    blk.brTrue = tgt; blk.succs.push_back(tgt);
                } else {
                    auto args = splitArgs(ins.rest);
                    blk.brCond = stripType(args[0]);
                    blk.brTrue = atoi(stripType(args[1]).c_str() + 1);
                    blk.brFalse = atoi(stripType(args[2]).c_str() + 1);
                    blk.succs.push_back(blk.brTrue);
                    blk.succs.push_back(blk.brFalse);
                }
            } else if (ins.op == "call") {
                if (ins.rest.find("@llvm.lifetime") != std::string::npos) ins.skip = true;
                else if (ins.rest.find("@dx.op.createHandleFromBinding") != std::string::npos) {
                    ins.skip = true;
                    if (ins.rest.find("2147420894") != std::string::npos) handleKind[ins.lhs] = "amdext";
                    else if (ins.rest.find("zeroinitializer") != std::string::npos) handleKind[ins.lhs] = "t0";
                    else if (ins.rest.find("i8 2") != std::string::npos) handleKind[ins.lhs] = "cb1";
                    else handleKind[ins.lhs] = "u0";
                } else if (ins.rest.find("@dx.op.annotateHandle") != std::string::npos) {
                    ins.skip = true;
                    auto lp = ins.rest.find('('), rp = ins.rest.rfind(')');
                    auto args = splitArgs(ins.rest.substr(lp + 1, rp - lp - 1));
                    handleKind[ins.lhs] = handleKind[stripType(args[1])];
                } else if (ins.rest.find("@dx.op.cbufferLoadLegacy") != std::string::npos) varTypes[ins.lhs] = "cbuf";
                else if (ins.rest.find("@dx.op.rawBufferLoad") != std::string::npos) {
                    varTypes[ins.lhs] = "resret";
                    auto lp = ins.rest.find('('), rp = ins.rest.rfind(')');
                    auto args = splitArgs(ins.rest.substr(lp + 1, rp - lp - 1));
                    ins.rawRes = handleKind[stripType(args[1])];
                    ins.rawAddr = stripType(args[2]);
                } else if (ins.rest.find("@dx.op.binary.f32") != std::string::npos ||
                           ins.rest.find("@dx.op.binary.f16") != std::string::npos ||
                           ins.rest.find("@dx.op.unary.f32") != std::string::npos) {
                    varTypes[ins.lhs] = "f32";
                } else if (ins.rest.find("@dx.op.atomicCompareExchange") != std::string::npos) {
                    varTypes[ins.lhs] = "i32";
                    auto lp = ins.rest.find('('), rp = ins.rest.rfind(')');
                    auto args = splitArgs(ins.rest.substr(lp + 1, rp - lp - 1));
                    ins.amdOp = (uint32_t)strtoul(stripType(args[2]).c_str(), nullptr, 10);
                    ins.amdArg0 = stripType(args[5]);
                    ins.amdArg1 = stripType(args[6]);
                    if (ins.amdOp == 0x50002631u) blk.isWaveLenLoop = true;
                } else if (!ins.lhs.empty()) varTypes[ins.lhs] = "i32";
            } else if (!ins.lhs.empty()) varTypes[ins.lhs] = "i32";
        }
    }

    // Lower ALL AmdExt WaveMatrix instruction groups to Pure SM 6.6 SWM calls!
    int tmpId = 0;
    for (auto& blk : blocks) {
        std::string curLoadOff, curLoadStride, curLoadRes, curLoadHandleLhs;
        std::string curStoreOff, curStoreStride, curStoreHandleLhs;
        std::string curLdsLoadOff, curLdsLoadStride;
        std::string curLdsStoreOff, curLdsStoreStride;
        std::string matA[8], matB[8], matC[8], matSingle[8];
        std::string activeOutTmp;

        for (size_t i = 0; i < blk.insts.size(); i++) {
            auto& ins = blk.insts[i];
            if (ins.amdOp == 0) {
                // Skip dummy rawBufferLoad / extractvalue / atomicrmw that ONLY feed WaveMatrix Load/Store/LDS!
                if (ins.op == "call" && ins.rest.find("@dx.op.rawBufferLoad") != std::string::npos) {
                    if ((!curLoadHandleLhs.empty() && ins.rawAddr == curLoadHandleLhs) ||
                        (!curStoreHandleLhs.empty() && ins.rawAddr == curStoreHandleLhs)) {
                        if (ins.rawAddr == curLoadHandleLhs) curLoadRes = ins.rawRes;
                        ins.skip = true;
                        if (i + 1 < blk.insts.size() && blk.insts[i+1].op == "extractvalue") blk.insts[i+1].skip = true;
                    }
                } else if (ins.op == "atomicrmw") {
                    // Dummy atomicrmw add 0 used as LDS handle for 0x2D/0x2E
                    ins.skip = true;
                }
                continue;
            }

            uint32_t op = ins.amdOp;
            uint32_t lo = op & 0xFFu;
            uint32_t hi = op >> 24;
            std::string a0 = valExpr(ins.amdArg0, varTypes);
            std::string a1 = valExpr(ins.amdArg1, varTypes);

            // 1. WaveMatrix Load (0x29)
            if (lo == 0x29u) {
                if (op == 0x50000029u) {
                    curLoadOff = a0; curLoadStride = a1; curLoadRes = "u0"; curLoadHandleLhs = ins.lhs;
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    std::string tn = "_swm" + std::to_string(tmpId++);
                    activeOutTmp = tn;
                    bool isFp8 = (op == 0x51000A29u || op == 0x51009A29u);
                    std::string offE = curLoadOff, strE = curLoadStride;
                    if (isFp8) {
                        offE = (curLoadRes == "t0")
                            ? ("(" + std::to_string(INIT_FP16_BASE) + "u + 2u * ((" + curLoadOff + ") - " + std::to_string(INIT_FP8_START) + "u))")
                            : ("(" + std::to_string(SCRATCH_FP16_BASE) + "u + 2u * (" + curLoadOff + "))");
                        strE = "((" + curLoadStride + ") * 2u)";
                    }
                    std::string fn;
                    if (op == 0x51000429u || op == 0x51000A29u) fn = (curLoadRes == "t0") ? "SwmLoadA_Init" : "SwmLoadA_Scr";
                    else if (op == 0x51009429u || op == 0x51009A29u) fn = (curLoadRes == "t0") ? "SwmLoadB_Init" : "SwmLoadB_Scr";
                    else fn = (curLoadRes == "t0") ? "SwmLoadBias_Init" : "SwmLoadBias_Scr";
                    ins.swmCode = "SWM " + tn + " = " + fn + "(" + offE + ", " + strE + ", _lane);";
                } else if (hi == 0x52u) {
                    int ri = regIdxFromSubOp(op);
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = " + activeOutTmp + ".r" + std::to_string(ri) + ";";
                }
            }
            // 2. WaveMatrix Store (0x2A)
            else if (lo == 0x2Au) {
                if (op == 0x5000002Au) {
                    curStoreOff = a0; curStoreStride = a1; curStoreHandleLhs = ins.lhs;
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    int pi = pairIdxFromSubOp(op);
                    matSingle[pi] = a0; matSingle[pi+1] = a1;
                    ins.skip = true;
                } else if (hi == 0x52u) {
                    bool isFp8 = (op == 0x52009A2Au);
                    std::string offE = isFp8 ? ("(" + std::to_string(SCRATCH_FP16_BASE) + "u + 2u * (" + curStoreOff + "))") : curStoreOff;
                    std::string strE = isFp8 ? ("((" + curStoreStride + ") * 2u)") : curStoreStride;
                    ins.swmCode = "SwmStoreB_Scr(" + offE + ", " + strE + ", _lane, SwmMake(" +
                        matSingle[0]+","+matSingle[1]+","+matSingle[2]+","+matSingle[3]+",0u,0u,0u,0u));";
                }
            }
            // 3. WaveMatrix MulAccum (0x28)
            else if (lo == 0x28u) {
                if (hi == 0x50u) {
                    uint32_t matId = (op >> 16) & 0xFFu;
                    int pi = pairIdxFromSubOp(op);
                    if (matId == 1) { matA[pi] = a0; matA[pi+1] = a1; }
                    else if (matId == 2) { matB[pi] = a0; matB[pi+1] = a1; }
                    else if (matId == 3) { matC[pi] = a0; matC[pi+1] = a1; }
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    std::string tn = "_swm" + std::to_string(tmpId++);
                    activeOutTmp = tn;
                    ins.swmCode = "SWM " + tn + " = SwmMulAccum("
                        "SwmMake("+matA[0]+","+matA[1]+","+matA[2]+","+matA[3]+",0u,0u,0u,0u), "
                        "SwmMake("+matB[0]+","+matB[1]+","+matB[2]+","+matB[3]+",0u,0u,0u,0u), "
                        "SwmMake("+matC[0]+","+matC[1]+","+matC[2]+","+matC[3]+","+matC[4]+","+matC[5]+","+matC[6]+","+matC[7]+"), "
                        "_lane, _wbase);";
                } else if (hi == 0x52u) {
                    int ri = regIdxFromSubOp(op);
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = " + activeOutTmp + ".r" + std::to_string(ri) + ";";
                }
            }
            // 4. WaveMatrix Convert (0x32)
            else if (lo == 0x32u) {
                if (hi == 0x50u) {
                    int pi = pairIdxFromSubOp(op);
                    matSingle[pi] = a0; matSingle[pi+1] = a1;
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    std::string tn = "_swm" + std::to_string(tmpId++);
                    activeOutTmp = tn;
                    std::string srcM = "SwmMake("+matSingle[0]+","+matSingle[1]+","+matSingle[2]+","+matSingle[3]+","+matSingle[4]+","+matSingle[5]+","+matSingle[6]+","+matSingle[7]+")";
                    if (op == 0x51002632u && (ins.amdArg0 == "20" || ins.amdArg0 == "26")) {
                        ins.swmCode = "SWM " + tn + " = SwmAccToB(" + srcM + ");";
                    } else if ((op == 0x51001432u || op == 0x51001A32u) && ins.amdArg0 == "38") {
                        ins.swmCode = "SWM " + tn + " = SwmBToAcc(" + srcM + ");";
                    } else {
                        ins.swmCode = "SWM " + tn + " = " + srcM + ";";
                    }
                } else if (hi == 0x52u) {
                    int ri = regIdxFromSubOp(op);
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = " + activeOutTmp + ".r" + std::to_string(ri) + ";";
                }
            }
            // 5. WaveMatrix Length (0x31)
            else if (lo == 0x31u) {
                ins.swmCode = valExpr(ins.lhs, varTypes) + " = 8u;";
            }
            // 6. WaveMatrix GetElement (0x30)
            else if (lo == 0x30u) {
                if (hi == 0x50u) {
                    int pi = pairIdxFromSubOp(op);
                    matSingle[pi] = a0; matSingle[pi+1] = a1;
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    std::string srcM = "SwmMake("+matSingle[0]+","+matSingle[1]+","+matSingle[2]+","+matSingle[3]+","+matSingle[4]+","+matSingle[5]+","+matSingle[6]+","+matSingle[7]+")";
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = SwmGetElem(" + srcM + ", " + a0 + ");";
                }
            }
            // 7. WaveMatrix SetElement (0x2F)
            else if (lo == 0x2Fu) {
                if (hi == 0x50u) {
                    int pi = pairIdxFromSubOp(op);
                    matSingle[pi] = a0; matSingle[pi+1] = a1;
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    std::string tn = "_swm" + std::to_string(tmpId++);
                    activeOutTmp = tn;
                    std::string srcM = "SwmMake("+matSingle[0]+","+matSingle[1]+","+matSingle[2]+","+matSingle[3]+","+matSingle[4]+","+matSingle[5]+","+matSingle[6]+","+matSingle[7]+")";
                    ins.swmCode = "SWM " + tn + " = SwmSetElem(" + srcM + ", " + a0 + ", " + a1 + ");";
                } else if (hi == 0x52u) {
                    int ri = regIdxFromSubOp(op);
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = " + activeOutTmp + ".r" + std::to_string(ri) + ";";
                }
            }
            // 8. WaveMatrix Fill (0x33)
            else if (lo == 0x33u) {
                if (hi == 0x50u) {
                    std::string tn = "_swm" + std::to_string(tmpId++);
                    activeOutTmp = tn;
                    ins.swmCode = "SWM " + tn + " = SwmFill(" + a0 + ");";
                } else if (hi == 0x51u) {
                    int ri = regIdxFromSubOp(op);
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = " + activeOutTmp + ".r" + std::to_string(ri) + ";";
                }
            }
            // 9. WaveMatrix ElementWise Add (0x35)
            else if (lo == 0x35u) {
                if (hi == 0x50u) {
                    uint32_t matId = (op >> 16) & 0xFFu;
                    int pi = pairIdxFromSubOp(op);
                    if (matId == 1) { matA[pi] = a0; matA[pi+1] = a1; }
                    else if (matId == 2) { matB[pi] = a0; matB[pi+1] = a1; }
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    std::string tn = "_swm" + std::to_string(tmpId++);
                    activeOutTmp = tn;
                    ins.swmCode = "SWM " + tn + " = SwmAddAcc("
                        "SwmMake("+matA[0]+","+matA[1]+","+matA[2]+","+matA[3]+","+matA[4]+","+matA[5]+","+matA[6]+","+matA[7]+"), "
                        "SwmMake("+matB[0]+","+matB[1]+","+matB[2]+","+matB[3]+","+matB[4]+","+matB[5]+","+matB[6]+","+matB[7]+"));";
                } else if (hi == 0x52u) {
                    int ri = regIdxFromSubOp(op);
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = " + activeOutTmp + ".r" + std::to_string(ri) + ";";
                }
            }
            // 10. WaveMatrix LoadLDS (0x2D)
            else if (lo == 0x2Du) {
                if (op == 0x5000002Du) {
                    curLdsLoadOff = a0; curLdsLoadStride = a1;
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    std::string tn = "_swm" + std::to_string(tmpId++);
                    activeOutTmp = tn;
                    // Row-major load from gsName[off + (mBase + i)*stride + col]
                    std::ostringstream ss;
                    ss << "SWM " << tn << "; { uint _c = _lane & 15u; uint _mb = (_lane >> 4u) * 8u; uint _b = (" << curLdsLoadOff << "); uint _s = (" << curLdsLoadStride << "); "
                       << tn << ".r0 = " << gsName << "[_b + (_mb+0u)*_s + _c]; "
                       << tn << ".r1 = " << gsName << "[_b + (_mb+1u)*_s + _c]; "
                       << tn << ".r2 = " << gsName << "[_b + (_mb+2u)*_s + _c]; "
                       << tn << ".r3 = " << gsName << "[_b + (_mb+3u)*_s + _c]; "
                       << tn << ".r4 = " << gsName << "[_b + (_mb+4u)*_s + _c]; "
                       << tn << ".r5 = " << gsName << "[_b + (_mb+5u)*_s + _c]; "
                       << tn << ".r6 = " << gsName << "[_b + (_mb+6u)*_s + _c]; "
                       << tn << ".r7 = " << gsName << "[_b + (_mb+7u)*_s + _c]; }";
                    ins.swmCode = ss.str();
                } else if (hi == 0x52u) {
                    int ri = regIdxFromSubOp(op);
                    ins.swmCode = valExpr(ins.lhs, varTypes) + " = " + activeOutTmp + ".r" + std::to_string(ri) + ";";
                }
            }
            // 11. WaveMatrix StoreLDS (0x2E)
            else if (lo == 0x2Eu) {
                if (op == 0x5000002Eu) {
                    curLdsStoreOff = a0; curLdsStoreStride = a1;
                    ins.skip = true;
                } else if (hi == 0x51u) {
                    int pi = pairIdxFromSubOp(op);
                    matSingle[pi] = a0; matSingle[pi+1] = a1;
                    ins.skip = true;
                } else if (hi == 0x52u) {
                    bool isColMajor = (op == 0x5200A62Eu);
                    std::ostringstream ss;
                    ss << "{ uint _c = _lane & 15u; uint _mb = (_lane >> 4u) * 8u; uint _b = (" << curLdsStoreOff << "); uint _s = (" << curLdsStoreStride << "); ";
                    if (isColMajor) {
                        for (int k = 0; k < 8; k++)
                            ss << gsName << "[_b + _c * _s + _mb + " << k << "u] = " << matSingle[k] << "; ";
                        // Ensure lane 0..15 immediately sees lane 16..31 writes when reading STORE_OUT!
                        if (ntY == 1 && ntZ == 1) ss << "GroupMemoryBarrierWithGroupSync(); ";
                    } else {
                        for (int k = 0; k < 8; k++)
                            ss << gsName << "[_b + (_mb + " << k << "u) * _s + _c] = " << matSingle[k] << "; ";
                    }
                    ss << "}";
                    ins.swmCode = ss.str();
                }
            }
        }
    }

    // Build CFG predecessors, Dominators, Post-Dominators, and Natural Loops
    int N = (int)blocks.size();
    std::vector<std::vector<int>> preds(N), succIdx(N);
    for (int u = 0; u < N; u++) {
        for (int sid : blocks[u].succs) {
            int v = idToIdx[sid];
            succIdx[u].push_back(v);
            preds[v].push_back(u);
        }
    }

    std::vector<BSet> dom(N, BSet(N));
    dom[0].set(0);
    for (int i = 1; i < N; i++) dom[i].setAll(N);
    bool changed = true;
    while (changed) {
        changed = false;
        for (int i = 1; i < N; i++) {
            BSet cur(N); cur.setAll(N);
            for (int p : preds[i]) cur = cur & dom[p];
            cur.set(i);
            if (cur != dom[i]) { dom[i] = cur; changed = true; }
        }
    }

    if (N <= 0) {
        fprintf(stderr, "ERROR: pass%d has 0 basic blocks in %s\n", pn, inPath);
        return false;
    }
    int retIdx = -1;
    for (int i = 0; i < N; i++) if (blocks[i].isRet) retIdx = i;
    if (retIdx < 0) {
        fprintf(stderr, "ERROR: pass%d has no ret block in %s\n", pn, inPath);
        return false;
    }
    std::vector<BSet> pdom(N, BSet(N));
    for (int i = 0; i < N; i++) pdom[i].setAll(N);
    pdom[retIdx] = BSet(N); pdom[retIdx].set(retIdx);
    changed = true;
    while (changed) {
        changed = false;
        for (int i = 0; i < N; i++) {
            if (i == retIdx) continue;
            BSet cur(N); cur.setAll(N);
            for (int s : succIdx[i]) cur = cur & pdom[s];
            cur.set(i);
            if (cur != pdom[i]) { pdom[i] = cur; changed = true; }
        }
    }
    std::vector<int> ipdom(N, -1);
    for (int u = 0; u < N; u++) {
        if (u == retIdx) continue;
        for (int cand = 0; cand < N; cand++) {
            if (cand == u || !pdom[u].test(cand)) continue;
            bool isImm = true;
            for (int other = 0; other < N; other++) {
                if (other == u || other == cand || !pdom[u].test(other)) continue;
                if (pdom[other].test(cand)) { isImm = false; break; }
            }
            if (isImm) { ipdom[u] = cand; break; }
        }
    }

    struct LoopInfo { int header = -1, latch = -1, exitIdx = -1; std::set<int> body; };
    std::map<int, LoopInfo> loops;
    for (int u = 0; u < N; u++) {
        for (int h : succIdx[u]) {
            if (dom[u].test(h)) {
                auto& L = loops[h];
                L.header = h; L.latch = u;
                L.body.insert(h); L.body.insert(u);
                std::queue<int> q; q.push(u);
                while (!q.empty()) {
                    int x = q.front(); q.pop();
                    if (x == h) continue;
                    for (int p : preds[x]) {
                        if (!L.body.count(p)) { L.body.insert(p); q.push(p); }
                    }
                }
            }
        }
    }
    for (auto& kv : loops) {
        auto& L = kv.second;
        for (int b : L.body) {
            for (int s : succIdx[b]) {
                if (!L.body.count(s)) L.exitIdx = s;
            }
        }
    }

    // Emit pure SM 6.6 HLSL (ZERO AmdExt!)
    std::ostringstream os;
    os << "// Pure SM 6.6 RDNA 2 / Universal Software-WMMA shader for mlfi_4k_pass" << pn << "\n";
    if (pn == 59 || pn == 166) os << "#define SWM_COMPACT_LOOP\n";
    os << "cbuffer CsTensorSizes : register(b1) { uint4 tensorSizes[92]; };\n";
    if (hasInit) os << "ByteAddressBuffer InitializerBuffer : register(t0);\n";
    os << "RWByteAddressBuffer ScratchBuffer : register(u0);\n";
    if (gsSize > 0) os << "groupshared uint " << gsName << "[" << gsSize << "];\n";
    os << "\n" << kSwmHeader << "\n";
    os << "[numthreads(" << ntX << ", " << ntY << ", " << ntZ << ")]\n";
    os << "void mlfi_4k_pass" << pn << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";
    os << "    uint _lane = _gtid.x & 31u;\n";
    os << "    uint _wbase = WaveGetLaneIndex() & ~31u;\n";

    for (auto& kv : allocas) os << "    uint a" << kv.first.substr(1) << "[" << kv.second << "];\n";
    for (auto& kv : varTypes) {
        std::string nm = kv.first.substr(1);
        if (kv.second == "i32") os << "    uint v" << nm << " = 0u;\n";
        else if (kv.second == "f32") os << "    float f" << nm << " = 0.0f;\n";
        else if (kv.second == "i1") os << "    bool b" << nm << " = false;\n";
        else if (kv.second == "cbuf") os << "    uint4 c" << nm << " = uint4(0u,0u,0u,0u);\n";
        else if (kv.second == "resret") os << "    uint r" << nm << " = 0u;\n";
    }

    auto emitEdgePhis = [&](int fromIdx, int toIdx, const std::string& ind) {
        int fromId = blocks[fromIdx].id, toId = blocks[toIdx].id;
        auto it = blockPhis.find(toId);
        if (it == blockPhis.end() || it->second.empty()) return;
        std::vector<size_t> active;
        for (size_t k = 0; k < it->second.size(); k++) {
            if (it->second[k].incoming.count(fromId)) active.push_back(k);
        }
        if (active.empty()) return;
        os << ind << "{\n";
        for (size_t k : active) {
            const auto& pi = it->second[k];
            const char* cty = (pi.ty == "f32") ? "float" : (pi.ty == "i1" ? "bool" : "uint");
            os << ind << "    " << cty << " _pt" << k << " = " << valExpr(pi.incoming.at(fromId), varTypes) << ";\n";
        }
        for (size_t k : active) {
            os << ind << "    " << valExpr(it->second[k].lhs, varTypes) << " = _pt" << k << ";\n";
        }
        os << ind << "}\n";
    };

    bool emitErr = false;
    auto emitBlockBody = [&](int bIdx, const std::string& ind) {
        const auto& blk = blocks[bIdx];
        for (const auto& ins : blk.insts) {
            if (ins.skip || ins.op=="phi" || ins.op=="alloca" || ins.op=="getelementptr" || ins.op=="br" || ins.op=="ret") continue;
            if (!ins.swmCode.empty()) {
                os << ind << ins.swmCode << "\n";
                continue;
            }
            std::string dst = ins.lhs.empty() ? "" : valExpr(ins.lhs, varTypes);
            if (ins.op == "add" || ins.op == "sub" || ins.op == "mul" || ins.op == "shl" || ins.op == "lshr" || ins.op == "and" || ins.op == "or" || ins.op == "sdiv" || ins.op == "srem") {
                auto args = splitArgs(ins.rest);
                std::string a = valExpr(stripType(args[0]), varTypes), b = valExpr(args[1], varTypes);
                if (ins.op == "add") os << ind << dst << " = " << a << " + " << b << ";\n";
                else if (ins.op == "sub") os << ind << dst << " = " << a << " - " << b << ";\n";
                else if (ins.op == "mul") os << ind << dst << " = " << a << " * " << b << ";\n";
                else if (ins.op == "shl") os << ind << dst << " = " << a << " << " << b << ";\n";
                else if (ins.op == "lshr") os << ind << dst << " = " << a << " >> " << b << ";\n";
                else if (ins.op == "and") os << ind << dst << " = (" << a << (varTypes[ins.lhs]=="i1"?" && ":" & ") << b << ");\n";
                else if (ins.op == "or")  os << ind << dst << " = (" << a << (varTypes[ins.lhs]=="i1"?" || ":" | ") << b << ");\n";
                else if (ins.op == "sdiv") os << ind << dst << " = uint(int(" << a << ") / int(" << b << "));\n";
                else if (ins.op == "srem") os << ind << dst << " = uint(int(" << a << ") % int(" << b << "));\n";
            } else if (ins.op == "fadd" || ins.op == "fsub" || ins.op == "fmul" || ins.op == "fdiv") {
                std::string r = ins.rest;
                if (r.rfind("fast ", 0) == 0) r = trim(r.substr(5));
                auto args = splitArgs(r);
                std::string a = valExpr(stripType(args[0]), varTypes), b = valExpr(args[1], varTypes);
                const char* sym = (ins.op=="fadd")?" + ":(ins.op=="fsub"?" - ":(ins.op=="fmul"?" * ":" / "));
                os << ind << dst << " = " << a << sym << b << ";\n";
            } else if (ins.op == "fptrunc") {
                auto sp1 = ins.rest.find(' '), sp2 = ins.rest.find(" to ");
                std::string srcTok = trim(ins.rest.substr(sp1 + 1, sp2 - (sp1 + 1)));
                os << ind << dst << " = f16tof32(f32tof16(" << valExpr(srcTok, varTypes) << "));\n";
            } else if (ins.op == "fpext") {
                auto sp1 = ins.rest.find(' '), sp2 = ins.rest.find(" to ");
                std::string srcTok = trim(ins.rest.substr(sp1 + 1, sp2 - (sp1 + 1)));
                os << ind << dst << " = " << valExpr(srcTok, varTypes) << ";\n";
            } else if (ins.op == "select") {
                auto args = splitArgs(ins.rest);
                os << ind << dst << " = (" << valExpr(stripType(args[0]), varTypes) << ") ? (" << valExpr(stripType(args[1]), varTypes) << ") : (" << valExpr(stripType(args[2]), varTypes) << ");\n";
            } else if (ins.op == "icmp") {
                auto sp = ins.rest.find(' ');
                std::string pred = ins.rest.substr(0, sp);
                auto args = splitArgs(ins.rest.substr(sp + 1));
                std::string a = valExpr(stripType(args[0]), varTypes), b = valExpr(args[1], varTypes);
                if (pred == "eq") os << ind << dst << " = (" << a << " == " << b << ");\n";
                else if (pred == "ne") os << ind << dst << " = (" << a << " != " << b << ");\n";
                else if (pred == "ult") os << ind << dst << " = (" << a << " < " << b << ");\n";
                else if (pred == "uge") os << ind << dst << " = (" << a << " >= " << b << ");\n";
                else if (pred == "ugt") os << ind << dst << " = (" << a << " > " << b << ");\n";
                else if (pred == "ule") os << ind << dst << " = (" << a << " <= " << b << ");\n";
                else if (pred == "slt") os << ind << dst << " = (int(" << a << ") < int(" << b << "));\n";
                else if (pred == "sge") os << ind << dst << " = (int(" << a << ") >= int(" << b << "));\n";
                else if (pred == "sgt") os << ind << dst << " = (int(" << a << ") > int(" << b << "));\n";
                else if (pred == "sle") os << ind << dst << " = (int(" << a << ") <= int(" << b << "));\n";
            } else if (ins.op == "fcmp") {
                std::string r = ins.rest;
                if (r.rfind("fast ", 0) == 0) r = trim(r.substr(5));
                auto sp = r.find(' ');
                std::string pred = r.substr(0, sp);
                auto args = splitArgs(r.substr(sp + 1));
                std::string a = valExpr(stripType(args[0]), varTypes), b = valExpr(args[1], varTypes);
                const char* opS = (pred=="ogt"||pred=="ugt")?" > ":((pred=="olt"||pred=="ult")?" < ":((pred=="oge"||pred=="uge")?" >= ":((pred=="ole"||pred=="ule")?" <= ":" == ")));
                os << ind << dst << " = (" << a << opS << b << ");\n";
            } else if (ins.op == "bitcast") {
                auto sp1 = ins.rest.find(' '), sp2 = ins.rest.find(" to ");
                std::string srcTok = trim(ins.rest.substr(sp1 + 1, sp2 - (sp1 + 1)));
                if (varTypes[ins.lhs] == "f32") os << ind << dst << " = asfloat(" << valExpr(srcTok, varTypes) << ");\n";
                else os << ind << dst << " = asuint(" << valExpr(srcTok, varTypes) << ");\n";
            } else if (ins.op == "load") {
                auto args = splitArgs(ins.rest);
                std::string ptr = stripType(args[1]);
                auto gi = gepMap.find(ptr);
                if (gi != gepMap.end()) {
                    std::string arr = (gi->second.first == gsName) ? gsName : ("a" + gi->second.first.substr(1));
                    os << ind << dst << " = " << arr << "[" << valExpr(gi->second.second, varTypes) << "];\n";
                } else {
                    os << ind << dst << " = a" << ptr.substr(1) << "[0u];\n";
                }
            } else if (ins.op == "store") {
                auto args = splitArgs(ins.rest);
                std::string val = valExpr(stripType(args[0]), varTypes), ptr = stripType(args[1]);
                auto gi = gepMap.find(ptr);
                if (gi != gepMap.end()) {
                    std::string arr = (gi->second.first == gsName) ? gsName : ("a" + gi->second.first.substr(1));
                    os << ind << arr << "[" << valExpr(gi->second.second, varTypes) << "] = " << val << ";\n";
                } else {
                    os << ind << "a" << ptr.substr(1) << "[0u] = " << val << ";\n";
                }
            } else if (ins.op == "extractvalue") {
                auto args = splitArgs(ins.rest);
                std::string src = stripType(args[0]);
                int idx = atoi(args[1].c_str());
                if (varTypes[src] == "cbuf") os << ind << dst << " = c" << src.substr(1) << "." << "xyzw"[idx] << ";\n";
                else if (varTypes[src] == "resret") os << ind << dst << " = r" << src.substr(1) << ";\n";
            } else if (ins.op == "call") {
                auto lp = ins.rest.find('('), rp = ins.rest.rfind(')');
                auto args = splitArgs(ins.rest.substr(lp + 1, rp - lp - 1));
                if (ins.rest.find("@dx.op.groupId") != std::string::npos) os << ind << dst << " = _gid." << "xyz"[atoi(stripType(args[1]).c_str())] << ";\n";
                else if (ins.rest.find("@dx.op.threadId.i32") != std::string::npos) os << ind << dst << " = _tid." << "xyz"[atoi(stripType(args[1]).c_str())] << ";\n";
                else if (ins.rest.find("@dx.op.threadIdInGroup") != std::string::npos) os << ind << dst << " = _gtid." << "xyz"[atoi(stripType(args[1]).c_str())] << ";\n";
                else if (ins.rest.find("@dx.op.cbufferLoadLegacy") != std::string::npos) os << ind << "c" << ins.lhs.substr(1) << " = tensorSizes[" << valExpr(stripType(args[2]), varTypes) << "];\n";
                else if (ins.rest.find("@dx.op.binary.i32") != std::string::npos) {
                    int dop = atoi(stripType(args[0]).c_str());
                    std::string a = valExpr(stripType(args[1]), varTypes), b = valExpr(stripType(args[2]), varTypes);
                    if (dop == 40)      os << ind << dst << " = min(" << a << ", " << b << ");\n";
                    else if (dop == 39) os << ind << dst << " = max(" << a << ", " << b << ");\n";
                    else if (dop == 38) os << ind << dst << " = uint(min(int(" << a << "), int(" << b << ")));\n";
                    else if (dop == 37) os << ind << dst << " = uint(max(int(" << a << "), int(" << b << ")));\n";
                    else { fprintf(stderr, "ERROR: pass%d unsupported @dx.op.binary.i32 opcode=%d\n", pn, dop); emitErr = true; }
                } else if (ins.rest.find("@dx.op.binary.f32") != std::string::npos || ins.rest.find("@dx.op.binary.f16") != std::string::npos) {
                    int dop = atoi(stripType(args[0]).c_str());
                    std::string a = valExpr(stripType(args[1]), varTypes), b = valExpr(stripType(args[2]), varTypes);
                    if (dop == 35)      os << ind << dst << " = max(" << a << ", " << b << ");\n";
                    else if (dop == 36) os << ind << dst << " = min(" << a << ", " << b << ");\n";
                    else { fprintf(stderr, "ERROR: pass%d unsupported @dx.op.binary.f32/f16 opcode=%d\n", pn, dop); emitErr = true; }
                } else if (ins.rest.find("@dx.op.unary.f32") != std::string::npos) {
                    int dop = atoi(stripType(args[0]).c_str());
                    std::string a = valExpr(stripType(args[1]), varTypes);
                    if (dop == 21)      os << ind << dst << " = exp2(" << a << ");\n";
                    else if (dop == 6)  os << ind << dst << " = abs(" << a << ");\n";
                    else if (dop == 7)  os << ind << dst << " = saturate(" << a << ");\n";
                    else if (dop == 22) os << ind << dst << " = frac(" << a << ");\n";
                    else if (dop == 23) os << ind << dst << " = log2(" << a << ");\n";
                    else if (dop == 24) os << ind << dst << " = sqrt(" << a << ");\n";
                    else if (dop == 25) os << ind << dst << " = rsqrt(" << a << ");\n";
                    else { fprintf(stderr, "ERROR: pass%d unsupported @dx.op.unary.f32 opcode=%d\n", pn, dop); emitErr = true; }
                } else if (ins.rest.find("@dx.op.legacyF32ToF16") != std::string::npos)
                    os << ind << dst << " = f32tof16(" << valExpr(stripType(args[1]), varTypes) << ");\n";
                else if (ins.rest.find("@dx.op.barrier") != std::string::npos)
                    os << ind << "GroupMemoryBarrierWithGroupSync();\n";
                else if (ins.rest.find("@dx.op.tertiary.i32") != std::string::npos) {
                    int dop = atoi(stripType(args[0]).c_str());
                    std::string a = valExpr(stripType(args[1]), varTypes), b = valExpr(stripType(args[2]), varTypes), c = valExpr(stripType(args[3]), varTypes);
                    if (dop == 49)      os << ind << dst << " = " << a << " * " << b << " + " << c << ";\n"; // UMad
                    else if (dop == 48) os << ind << dst << " = uint(int(" << a << ") * int(" << b << ") + int(" << c << "));\n"; // IMad
                    else { fprintf(stderr, "ERROR: pass%d unsupported @dx.op.tertiary.i32 opcode=%d\n", pn, dop); emitErr = true; }
                }
                else if (ins.rest.find("@dx.op.rawBufferLoad") != std::string::npos)
                    os << ind << "r" << ins.lhs.substr(1) << " = " << (ins.rawRes=="t0"?"InitializerBuffer":"ScratchBuffer") << ".Load(" << valExpr(ins.rawAddr, varTypes) << ");\n";
                else if (ins.rest.find("@dx.op.rawBufferStore") != std::string::npos) {
                    std::string addrE = valExpr(stripType(args[2]), varTypes);
                    int mask = atoi(stripType(args[8]).c_str());
                    if (mask == 15) {
                        os << ind << "ScratchBuffer.Store4(" << addrE << ", uint4("
                           << valExpr(stripType(args[4]), varTypes) << ", " << valExpr(stripType(args[5]), varTypes) << ", "
                           << valExpr(stripType(args[6]), varTypes) << ", " << valExpr(stripType(args[7]), varTypes) << "));\n";
                    } else if (mask == 7) {
                        os << ind << "ScratchBuffer.Store3(" << addrE << ", uint3("
                           << valExpr(stripType(args[4]), varTypes) << ", " << valExpr(stripType(args[5]), varTypes) << ", "
                           << valExpr(stripType(args[6]), varTypes) << "));\n";
                    } else if (mask == 3) {
                        os << ind << "ScratchBuffer.Store2(" << addrE << ", uint2("
                           << valExpr(stripType(args[4]), varTypes) << ", " << valExpr(stripType(args[5]), varTypes) << "));\n";
                    } else {
                        os << ind << "ScratchBuffer.Store(" << addrE << ", " << valExpr(stripType(args[4]), varTypes) << ");\n";
                    }
                }
            }
        }
    };

    std::function<void(int, int, int, const std::string&)> emitRegion = [&](int cur, int stopAt, int activeLoopHdr, const std::string& ind) {
        while (cur != -1 && cur != stopAt) {
            auto lit = loops.find(cur);
            if (lit != loops.end() && cur != activeLoopHdr) {
                const auto& L = lit->second;
                os << ind << "[loop] while (true) {\n";
                emitRegion(cur, L.exitIdx, cur, ind + "    ");
                os << ind << "}\n";
                cur = L.exitIdx;
                continue;
            }
            const auto& blk = blocks[cur];
            emitBlockBody(cur, ind);
            if (blk.isRet) { os << ind << "return;\n"; return; }
            if (blk.brCond.empty()) {
                int nxt = idToIdx[blk.brTrue];
                emitEdgePhis(cur, nxt, ind);
                if (nxt == activeLoopHdr) { os << ind << "continue;\n"; return; }
                if (nxt == stopAt) return;
                cur = nxt;
            } else {
                int tIdx = idToIdx[blk.brTrue], fIdx = idToIdx[blk.brFalse];
                std::string cond = valExpr(blk.brCond, varTypes);
                bool tIsBack = (tIdx == activeLoopHdr), fIsBack = (fIdx == activeLoopHdr);
                bool tIsExit = (activeLoopHdr != -1 && tIdx == loops[activeLoopHdr].exitIdx);
                bool fIsExit = (activeLoopHdr != -1 && fIdx == loops[activeLoopHdr].exitIdx);
                if (tIsBack || fIsBack || tIsExit || fIsExit) {
                    os << ind << "if (" << cond << ") {\n";
                    emitEdgePhis(cur, tIdx, ind + "    ");
                    if (tIsBack) os << ind << "    continue;\n";
                    else if (tIsExit) os << ind << "    break;\n";
                    else emitRegion(tIdx, stopAt, activeLoopHdr, ind + "    ");
                    os << ind << "} else {\n";
                    emitEdgePhis(cur, fIdx, ind + "    ");
                    if (fIsBack) os << ind << "    continue;\n";
                    else if (fIsExit) os << ind << "    break;\n";
                    else emitRegion(fIdx, stopAt, activeLoopHdr, ind + "    ");
                    os << ind << "}\n";
                    return;
                }
                int merge = ipdom[cur];
                if (activeLoopHdr != -1 && merge != -1 && !loops[activeLoopHdr].body.count(merge)) merge = stopAt;
                os << ind << "if (" << cond << ") {\n";
                emitEdgePhis(cur, tIdx, ind + "    ");
                if (tIdx != merge && tIdx != stopAt) emitRegion(tIdx, merge, activeLoopHdr, ind + "    ");
                os << ind << "} else {\n";
                emitEdgePhis(cur, fIdx, ind + "    ");
                if (fIdx != merge && fIdx != stopAt) emitRegion(fIdx, merge, activeLoopHdr, ind + "    ");
                os << ind << "}\n";
                cur = merge;
            }
        }
    };

    emitRegion(0, -1, -1, "    ");
    os << "}\n";

    if (emitErr) return false;
    FILE* fo = fopen(outPath, "wb");
    if (!fo) {
        fprintf(stderr, "ERROR: Failed to open output %s\n", outPath);
        return false;
    }
    std::string outStr = os.str();
    bool writeOk = (fwrite(outStr.data(), 1, outStr.size(), fo) == outStr.size()) && (fclose(fo) == 0);
    if (!writeOk) {
        fprintf(stderr, "ERROR: Failed to write output %s\n", outPath);
        return false;
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <ll_input_dir> <rdna2_hlsl_out_dir>\n", argv[0]);
        return 1;
    }
    std::string inDir = argv[1];
    std::string outDir = argv[2];
    if (!inDir.empty() && inDir.back() != '\\' && inDir.back() != '/') inDir.push_back('/');
    if (!outDir.empty() && outDir.back() != '\\' && outDir.back() != '/') outDir.push_back('/');
    static const int kWmmaPasses[] = {
        2,4,6,8,10,12,14,16,20,22,24,26,29,32,35,38,41,44,47,50,52,57,59,61,
        63,65,67,69,71,73,75,77,79,81,86,88,90,92,94,96,98,100,102,104,106,108,
        110,115,117,119,121,124,127,130,133,136,139,142,145,147,154,156,158,160,
        162,164,166,168,170,172,174,176,178,180,182,184,186,188
    };
    int ok = 0, total = (int)(sizeof(kWmmaPasses)/sizeof(kWmmaPasses[0]));
    for (int pn : kWmmaPasses) {
        std::string inP = inDir + "mlfi_4k_pass" + std::to_string(pn) + ".ll";
        std::string outP = outDir + "mlfi_4k_pass" + std::to_string(pn) + "_rdna2.hlsl";
        if (transpileOne(pn, inP.c_str(), outP.c_str())) ok++;
        else fprintf(stderr, "FAILED transpile pass%d\n", pn);
    }
    printf("Transpiled %d / %d RDNA2 Pure-SM6.6 shaders!\n", ok, total);
    return (ok == total) ? 0 : 1;
}
