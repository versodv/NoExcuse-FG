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
    bool isWaveLoadFP8 = false;
    bool isWaveStoreFP8 = false;
    std::string waveResKind;
};

struct Block {
    int id = 0;
    std::vector<Inst> insts;
    std::vector<int> succs;
    std::string brCond; // non-empty if conditional br
    int brTrue = -1, brFalse = -1;
    bool isRet = false;
    bool isWaveLenLoop = false; // has 0x50002631 loop condition (runtime WaveMatrix_Length, don't force [unroll])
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

static bool transpileOne(int pn, const char* inPath, const char* outPath) {
    FILE* f = fopen(inPath, "r");
    if (!f) return false;

    std::vector<Block> blocks;
    std::map<int, int> idToIdx;
    bool inFn = false, hasInit = false, hasAmdExt = false;
    char lineBuf[4096];

    while (fgets(lineBuf, sizeof(lineBuf), f)) {
        std::string raw(lineBuf);
        if (raw.find("InitializerBuffer") != std::string::npos) hasInit = true;
        if (raw.find("AmdExtD3DShaderIntrinsicsUAV") != std::string::npos) hasAmdExt = true;
        std::string t = trim(raw);
        if (t.rfind("define void @mlfi_4k_", 0) == 0) {
            inFn = true;
            Block b; b.id = 0; idToIdx[0] = 0; blocks.push_back(b);
            continue;
        }
        if (inFn && t == "}") { inFn = false; break; }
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
    std::map<std::string, std::pair<std::string, std::string>> gepMap;
    std::map<int, std::vector<PhiInfo>> blockPhis;

    for (auto& blk : blocks) {
        for (auto& ins : blk.insts) {
            if (ins.op == "alloca") {
                allocas[ins.lhs] = atoi(ins.rest.c_str() + ins.rest.find('[') + 1);
                varTypes[ins.lhs] = "ptr";
            } else if (ins.op == "getelementptr") {
                auto args = splitArgs(ins.rest);
                gepMap[ins.lhs] = {stripType(args[1]), stripType(args[3])};
                varTypes[ins.lhs] = "ptr";
            } else if (ins.op == "icmp") { varTypes[ins.lhs] = "i1"; }
            else if (ins.op == "fadd") { varTypes[ins.lhs] = "f32"; }
            else if (ins.op == "bitcast") {
                if (ins.rest.find(" to float") != std::string::npos) varTypes[ins.lhs] = "f32";
                else if (ins.rest.find(" to i32") != std::string::npos) varTypes[ins.lhs] = "i32";
                else { ins.skip = true; varTypes[ins.lhs] = "ptr"; }
            } else if (ins.op == "phi") {
                if (ins.rest.rfind("float ", 0) == 0) varTypes[ins.lhs] = "f32";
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
            } else if (ins.op == "ret") {
                blk.isRet = true;
            } else if (ins.op == "br") {
                if (ins.rest.rfind("label ", 0) == 0) {
                    int tgt = atoi(ins.rest.c_str() + 7);
                    blk.brTrue = tgt;
                    blk.succs.push_back(tgt);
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
                } else if (ins.rest.find("@dx.op.binary.f32") != std::string::npos) varTypes[ins.lhs] = "f32";
                else if (ins.rest.find("@dx.op.atomicCompareExchange") != std::string::npos) {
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

    // Rewrite FP8 -> FP16 WaveMatrix ops
    for (auto& blk : blocks) {
        for (size_t i = 0; i < blk.insts.size(); i++) {
            auto& ins = blk.insts[i];
            if (ins.amdOp == 0x50000029u) {
                std::string resK;
                for (size_t j = i + 1; j < blk.insts.size() && j <= i + 8; j++) {
                    auto& nxt = blk.insts[j];
                    if (!nxt.rawRes.empty()) resK = nxt.rawRes;
                    if ((nxt.amdOp >> 24) == 0x51 && (nxt.amdOp & 0xFF) == 0x29) {
                        if (nxt.amdOp == 0x51000A29u || nxt.amdOp == 0x51009A29u) {
                            ins.isWaveLoadFP8 = true; ins.waveResKind = resK;
                            nxt.amdOp = (nxt.amdOp == 0x51000A29u) ? 0x51000429u : 0x51009429u;
                        }
                        break;
                    }
                }
            } else if (ins.amdOp == 0x5000002Au) {
                for (size_t j = i + 1; j < blk.insts.size() && j <= i + 16; j++) {
                    auto& nxt = blk.insts[j];
                    if ((nxt.amdOp >> 24) == 0x52 && (nxt.amdOp & 0xFF) == 0x2A) {
                        if (nxt.amdOp == 0x52009A2Au) { ins.isWaveStoreFP8 = true; nxt.amdOp = 0x5200942Au; }
                        break;
                    }
                }
            } else if (ins.amdOp == 0x51000728u) ins.amdOp = 0x51000528u;
            else if (ins.amdOp == 0x51002632u && ins.amdArg0 == "26") ins.amdArg0 = "20";
            else if (ins.amdOp == 0x51001A32u) { ins.amdOp = 0x51001432u; if (ins.amdArg0 == "26") ins.amdArg0 = "20"; }
        }
    }

    // Build CFG predecessors, Dominators, Post-Dominators, and Natural Loops!
    int N = (int)blocks.size();
    std::vector<std::vector<int>> preds(N), succIdx(N);
    for (int u = 0; u < N; u++) {
        for (int sid : blocks[u].succs) {
            int v = idToIdx[sid];
            succIdx[u].push_back(v);
            preds[v].push_back(u);
        }
    }

    if (N <= 0) {
        fprintf(stderr, "ERROR: pass%d has 0 basic blocks in %s\n", pn, inPath);
        return false;
    }

    // Compute dominators using dynamic bitsets (arbitrary N, zero 1ULL<<64 UB)
    struct BSet {
        std::vector<uint64_t> w;
        BSet() = default;
        explicit BSet(int n) : w((size_t)((n + 63) / 64), 0ULL) {}
        void setAll(int n) {
            w.assign((size_t)((n + 63) / 64), ~0ULL);
            if (n % 64) w.back() = (1ULL << (n % 64)) - 1ULL;
        }
        void set(int b) { w[(size_t)(b >> 6)] |= (1ULL << (b & 63)); }
        bool test(int b) const { return ((w[(size_t)(b >> 6)] >> (b & 63)) & 1ULL) != 0ULL; }
        bool operator!=(const BSet& o) const { return w != o.w; }
        BSet operator&(const BSet& o) const {
            BSet r; r.w.resize(w.size());
            for (size_t i = 0; i < w.size(); i++) r.w[i] = w[i] & o.w[i];
            return r;
        }
    };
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

    // Compute post-dominators (exit node = ret block)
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
    // Immediate post-dominator ipdom[u]
    std::vector<int> ipdom(N, -1);
    for (int u = 0; u < N; u++) {
        if (u == retIdx) continue;
        // Strict post-dominators of u
        for (int cand = 0; cand < N; cand++) {
            if (cand == u || !pdom[u].test(cand)) continue;
            bool isImm = true;
            for (int other = 0; other < N; other++) {
                if (other == u || other == cand || !pdom[u].test(other)) continue;
                if (pdom[other].test(cand)) { isImm = false; break; } // other is closer to u than cand
            }
            if (isImm) { ipdom[u] = cand; break; }
        }
    }

    // Natural loops: map headerIdx -> {latchIdx, bodySet, exitIdx}
    struct LoopInfo {
        int header = -1, latch = -1, exitIdx = -1;
        std::set<int> body;
    };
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

    // Emit HLSL!
    std::ostringstream os;
    os << "// Structured RDNA 3 FP16 WMMA shader for mlfi_4k_pass" << pn << "\n";
    os << "cbuffer CsTensorSizes : register(b1) { uint4 tensorSizes[92]; };\n";
    if (hasInit)   os << "ByteAddressBuffer InitializerBuffer : register(t0);\n";
    os << "RWByteAddressBuffer ScratchBuffer : register(u0);\n";
    if (hasAmdExt) os << "RWByteAddressBuffer AmdExtD3DShaderIntrinsicsUAV : register(u0, space2147420894);\n\n";
    if (hasAmdExt) {
        os << "uint AmdExtOp(uint op, uint a, uint b) {\n";
        os << "    uint prev;\n";
        os << "    AmdExtD3DShaderIntrinsicsUAV.InterlockedCompareExchange(op, a, b, prev);\n";
        os << "    return prev;\n";
        os << "}\n\n";
    }
    os << "[WaveSize(32)]\n[numthreads(32, 1, 1)]\n";
    os << "void mlfi_4k_pass" << pn << "(uint3 _gid : SV_GroupID, uint3 _tid : SV_DispatchThreadID, uint3 _gtid : SV_GroupThreadID) {\n";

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
            } else if (ins.op == "fadd") {
                auto args = splitArgs(ins.rest);
                os << ind << dst << " = " << valExpr(stripType(args[0]), varTypes) << " + " << valExpr(args[1], varTypes) << ";\n";
            } else if (ins.op == "icmp") {
                auto sp = ins.rest.find(' ');
                std::string pred = ins.rest.substr(0, sp);
                auto args = splitArgs(ins.rest.substr(sp + 1));
                std::string a = valExpr(stripType(args[0]), varTypes), b = valExpr(args[1], varTypes);
                if (pred == "eq") os << ind << dst << " = (" << a << " == " << b << ");\n";
                else if (pred == "ne") os << ind << dst << " = (" << a << " != " << b << ");\n";
                else if (pred == "ult") os << ind << dst << " = (" << a << " < " << b << ");\n";
                else if (pred == "uge") os << ind << dst << " = (" << a << " >= " << b << ");\n";
                else if (pred == "slt") os << ind << dst << " = (int(" << a << ") < int(" << b << "));\n";
                else if (pred == "sge") os << ind << dst << " = (int(" << a << ") >= int(" << b << "));\n";
            } else if (ins.op == "bitcast") {
                auto sp1 = ins.rest.find(' '), sp2 = ins.rest.find(" to ");
                std::string srcTok = trim(ins.rest.substr(sp1 + 1, sp2 - (sp1 + 1)));
                if (varTypes[ins.lhs] == "f32") os << ind << dst << " = asfloat(" << valExpr(srcTok, varTypes) << ");\n";
                else os << ind << dst << " = asuint(" << valExpr(srcTok, varTypes) << ");\n";
            } else if (ins.op == "load") {
                auto args = splitArgs(ins.rest);
                std::string ptr = stripType(args[1]);
                auto gi = gepMap.find(ptr);
                if (gi != gepMap.end()) os << ind << dst << " = a" << gi->second.first.substr(1) << "[" << valExpr(gi->second.second, varTypes) << "];\n";
                else os << ind << dst << " = a" << ptr.substr(1) << "[0u];\n";
            } else if (ins.op == "store") {
                auto args = splitArgs(ins.rest);
                std::string val = valExpr(stripType(args[0]), varTypes), ptr = stripType(args[1]);
                auto gi = gepMap.find(ptr);
                if (gi != gepMap.end()) os << ind << "a" << gi->second.first.substr(1) << "[" << valExpr(gi->second.second, varTypes) << "] = " << val << ";\n";
                else os << ind << "a" << ptr.substr(1) << "[0u] = " << val << ";\n";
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
                } else if (ins.rest.find("@dx.op.binary.f32") != std::string::npos) {
                    int dop = atoi(stripType(args[0]).c_str());
                    std::string a = valExpr(stripType(args[1]), varTypes), b = valExpr(stripType(args[2]), varTypes);
                    if (dop == 35)      os << ind << dst << " = max(" << a << ", " << b << ");\n";
                    else if (dop == 36) os << ind << dst << " = min(" << a << ", " << b << ");\n";
                    else { fprintf(stderr, "ERROR: pass%d unsupported @dx.op.binary.f32 opcode=%d\n", pn, dop); emitErr = true; }
                } else if (ins.rest.find("@dx.op.tertiary.i32") != std::string::npos) {
                    int dop = atoi(stripType(args[0]).c_str());
                    std::string a = valExpr(stripType(args[1]), varTypes), b = valExpr(stripType(args[2]), varTypes), c = valExpr(stripType(args[3]), varTypes);
                    if (dop == 49)      os << ind << dst << " = " << a << " * " << b << " + " << c << ";\n"; // UMad
                    else if (dop == 48) os << ind << dst << " = uint(int(" << a << ") * int(" << b << ") + int(" << c << "));\n"; // IMad
                    else { fprintf(stderr, "ERROR: pass%d unsupported @dx.op.tertiary.i32 opcode=%d\n", pn, dop); emitErr = true; }
                }
                else if (ins.rest.find("@dx.op.rawBufferLoad") != std::string::npos) os << ind << "r" << ins.lhs.substr(1) << " = " << (ins.rawRes=="t0"?"InitializerBuffer":"ScratchBuffer") << ".Load(" << valExpr(ins.rawAddr, varTypes) << ");\n";
                else if (ins.rest.find("@dx.op.rawBufferStore") != std::string::npos) {
                    std::string addrE = valExpr(stripType(args[2]), varTypes);
                    os << ind << "{ uint _za = " << SCRATCH_FP16_BASE << "u + 2u * (" << addrE << "); ScratchBuffer.Store4(_za, uint4(0u,0u,0u,0u)); ScratchBuffer.Store4(_za + 16u, uint4(0u,0u,0u,0u)); }\n";
                } else if (ins.rest.find("@dx.op.atomicCompareExchange") != std::string::npos) {
                    std::string a0 = valExpr(ins.amdArg0, varTypes), a1 = valExpr(ins.amdArg1, varTypes);
                    if (ins.isWaveLoadFP8) {
                        a0 = (ins.waveResKind == "t0")
                            ? ("(" + std::to_string(INIT_FP16_BASE) + "u + 2u * ((" + a0 + ") - " + std::to_string(INIT_FP8_START) + "u))")
                            : ("(" + std::to_string(SCRATCH_FP16_BASE) + "u + 2u * (" + a0 + "))");
                        a1 = "((" + a1 + ") * 2u)";
                    } else if (ins.isWaveStoreFP8) {
                        a0 = "(" + std::to_string(SCRATCH_FP16_BASE) + "u + 2u * (" + a0 + "))";
                        a1 = "((" + a1 + ") * 2u)";
                    }
                    char opHex[32]; snprintf(opHex, sizeof(opHex), "0x%08Xu", ins.amdOp);
                    if (!dst.empty()) os << ind << dst << " = AmdExtOp(" << opHex << ", " << a0 << ", " << a1 << ");\n";
                    else os << ind << "AmdExtOp(" << opHex << ", " << a0 << ", " << a1 << ");\n";
                }
            }
        }
    };

    // Structured recursive emitter!
    std::function<void(int, int, int, const std::string&)> emitRegion = [&](int cur, int stopAt, int activeLoopHdr, const std::string& ind) {
        while (cur != -1 && cur != stopAt) {
            // Check if cur is a loop header (and NOT the loop we are already inside!)
            auto lit = loops.find(cur);
            if (lit != loops.end() && cur != activeLoopHdr) {
                const auto& L = lit->second;
                // Only add [unroll] if NOT a WaveMatrix_Length runtime loop (0x50002631)
                bool isWaveLen = blocks[cur].isWaveLenLoop;
                os << ind << (isWaveLen ? "[loop] while (true) {\n" : "[unroll] while (true) {\n");
                // Emit loop body starting at cur with activeLoopHdr = cur!
                emitRegion(cur, L.exitIdx, cur, ind + "    ");
                os << ind << "}\n";
                cur = L.exitIdx;
                continue;
            }

            const auto& blk = blocks[cur];
            emitBlockBody(cur, ind);

            if (blk.isRet) {
                os << ind << "return;\n";
                return;
            }

            if (blk.brCond.empty()) {
                int nxt = idToIdx[blk.brTrue];
                emitEdgePhis(cur, nxt, ind);
                if (nxt == activeLoopHdr) { os << ind << "continue;\n"; return; }
                if (nxt == stopAt) return;
                cur = nxt;
            } else {
                int tIdx = idToIdx[blk.brTrue];
                int fIdx = idToIdx[blk.brFalse];
                std::string cond = valExpr(blk.brCond, varTypes);

                // Special case: loop exit / backedge branch!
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

                // Normal structured if-then-else converging at merge = ipdom[cur]
                int merge = ipdom[cur];
                if (activeLoopHdr != -1 && merge != -1 && !loops[activeLoopHdr].body.count(merge)) {
                    merge = stopAt;
                }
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
    printf("pass%d: N=%d loops=%zu -> %zu B structured HLSL\n", pn, N, loops.size(), outStr.size());
    return true;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <ll_input_dir> <island_hlsl_out_dir>\n", argv[0]);
        return 1;
    }
    std::string inDir = argv[1];
    std::string outDir = argv[2];
    if (!inDir.empty() && inDir.back() != '\\' && inDir.back() != '/') inDir.push_back('/');
    if (!outDir.empty() && outDir.back() != '\\' && outDir.back() != '/') outDir.push_back('/');
    int ok = 0;
    for (int pn = 156; pn <= 186; pn++) {
        std::string inP = inDir + "mlfi_4k_pass" + std::to_string(pn) + ".ll";
        std::string outP = outDir + "mlfi_4k_pass" + std::to_string(pn) + "_fp16.hlsl";
        if (transpileOne(pn, inP.c_str(), outP.c_str())) ok++;
    }
    printf("Structured transpiled %d / 31 shaders!\n", ok);
    return (ok == 31) ? 0 : 1;
}
