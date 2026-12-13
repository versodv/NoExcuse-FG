// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#include <windows.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>

// Native Windows ntdll compression (Windows 8/10/11)
typedef LONG (NTAPI *PFN_RtlGetCompressionWorkSpaceSize)(USHORT, PULONG, PULONG);
typedef LONG (NTAPI *PFN_RtlCompressBuffer)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, ULONG, PULONG, PVOID);

static const uint16_t FMT_XPRESS_HUFF = 0x0004 | 0x0100; // XPRESS_HUFF | MAXIMUM

#pragma pack(push, 1)
struct PackEntry {
    uint32_t passId;
    uint32_t offset;
    uint32_t size;
};
struct PackHeader {
    uint32_t magic;      // 'R3IS' (0x53493352)
    uint32_t count;
    uint32_t rawSize;
    uint32_t compSize;
};
#pragma pack(pop)

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <island_dxbc_dir> <out_rdna3_island.bin>\n", argv[0]);
        return 1;
    }
    std::string islDir = argv[1];
    std::string outPath = argv[2];
    if (!islDir.empty() && islDir.back() != '\\' && islDir.back() != '/') islDir.push_back('/');

    std::vector<PackEntry> entries;
    std::vector<uint8_t> payload;

    for (int pn = 156; pn <= 186; ++pn) {
        std::string path = islDir + "mlfi_4k_pass" + std::to_string(pn) + "_fp16.dxbc";
        std::ifstream f(path, std::ios::binary);
        if (!f) {
            fprintf(stderr, "Missing %s\n", path.c_str());
            return 1;
        }
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
        if (d.empty()) {
            fprintf(stderr, "Empty shader file %s\n", path.c_str());
            return 1;
        }
        PackEntry e;
        e.passId = (uint32_t)pn;
        e.offset = (uint32_t)payload.size();
        e.size   = (uint32_t)d.size();
        entries.push_back(e);
        payload.insert(payload.end(), d.begin(), d.end());
    }

    std::vector<uint8_t> raw;
    size_t entBytes = entries.size() * sizeof(PackEntry);
    raw.resize(entBytes + payload.size());
    memcpy(raw.data(), entries.data(), entBytes);
    memcpy(raw.data() + entBytes, payload.data(), payload.size());

    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (!ntdll) {
        fprintf(stderr, "Failed to resolve ntdll.dll\n");
        return 1;
    }
    auto pWork = (PFN_RtlGetCompressionWorkSpaceSize)GetProcAddress(ntdll, "RtlGetCompressionWorkSpaceSize");
    auto pComp = (PFN_RtlCompressBuffer)GetProcAddress(ntdll, "RtlCompressBuffer");
    if (!pWork || !pComp) {
        fprintf(stderr, "Failed to resolve RtlCompressBuffer exports from ntdll.dll\n");
        return 1;
    }

    ULONG wsComp = 0, wsFrag = 0;
    LONG wsSt = pWork(FMT_XPRESS_HUFF, &wsComp, &wsFrag);
    if (wsSt != 0) {
        fprintf(stderr, "RtlGetCompressionWorkSpaceSize failed: 0x%08lX\n", wsSt);
        return 1;
    }
    std::vector<uint8_t> ws(wsComp);
    std::vector<uint8_t> comp(raw.size() + 65536);
    ULONG finalComp = 0;
    LONG st = pComp(FMT_XPRESS_HUFF, raw.data(), (ULONG)raw.size(), comp.data(), (ULONG)comp.size(), 4096, &finalComp, ws.data());
    if (st != 0 || finalComp == 0) {
        fprintf(stderr, "RtlCompressBuffer failed: 0x%08lX\n", st);
        return 1;
    }
    comp.resize(finalComp);

    PackHeader hdr;
    hdr.magic    = 0x53493352u; // 'R3IS'
    hdr.count    = (uint32_t)entries.size();
    hdr.rawSize  = (uint32_t)raw.size();
    hdr.compSize = (uint32_t)comp.size();

    std::ofstream of(outPath, std::ios::binary);
    if (!of) {
        fprintf(stderr, "Failed to write %s\n", outPath.c_str());
        return 1;
    }
    of.write((const char*)&hdr, sizeof(hdr));
    of.write((const char*)comp.data(), comp.size());
    if (!of.good()) {
        fprintf(stderr, "Failed while writing %s\n", outPath.c_str());
        return 1;
    }
    printf("Packed %u RDNA3 FP16 island shaders: raw=%u B -> compressed=%u B (%.2fx ratio!)\n",
        hdr.count, hdr.rawSize, hdr.compSize, double(hdr.rawSize) / double(hdr.compSize));
    return 0;
}
