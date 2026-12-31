// Copyright (c) 2026 versodv. All Rights Reserved.
// Licensed under the Source-Available (All Rights Reserved) license in LICENSE.
#ifdef _WIN32
#include <windows.h>
#endif
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <vector>
#include <string>

namespace {

#ifdef _WIN32
// Native Windows ntdll compression (Windows 8/10/11)
typedef LONG (NTAPI *PFN_RtlGetCompressionWorkSpaceSize)(USHORT, PULONG, PULONG);
typedef LONG (NTAPI *PFN_RtlCompressBuffer)(USHORT, PUCHAR, ULONG, PUCHAR, ULONG, ULONG, PULONG, PVOID);

// Cross-compatible ntdll compression: LZNT1 works natively on both Windows AND Wine/Proton
// (Wine's ntdll does not implement XPRESS_HUFF and returns STATUS_UNSUPPORTED_COMPRESSION).
// Falls back to uncompressed storage (compSize == rawSize) if compression fails or doesn't shrink.
static const uint16_t FMT_LZNT1_MAX = 0x0002 | 0x0100; // COMPRESSION_FORMAT_LZNT1 | COMPRESSION_ENGINE_MAXIMUM
#endif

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

} // namespace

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

    std::vector<uint8_t> comp;
    bool compressed = false;
#ifdef _WIN32 // other systems store the pack uncompressed
    HMODULE ntdll = GetModuleHandleA("ntdll.dll");
    if (ntdll) {
        auto pWork = (PFN_RtlGetCompressionWorkSpaceSize)GetProcAddress(ntdll, "RtlGetCompressionWorkSpaceSize");
        auto pComp = (PFN_RtlCompressBuffer)GetProcAddress(ntdll, "RtlCompressBuffer");
        if (pWork && pComp) {
            ULONG wsComp = 0, wsFrag = 0;
            if (pWork(FMT_LZNT1_MAX, &wsComp, &wsFrag) == 0 && wsComp > 0) {
                std::vector<uint8_t> ws(wsComp);
                comp.resize(raw.size() + 65536);
                ULONG finalComp = 0;
                LONG st = pComp(FMT_LZNT1_MAX, raw.data(), (ULONG)raw.size(), comp.data(), (ULONG)comp.size(), 4096, &finalComp, ws.data());
                if (st == 0 && finalComp > 0 && finalComp < raw.size()) {
                    comp.resize(finalComp);
                    compressed = true;
                }
            }
        }
    }
#endif
    if (!compressed) {
        comp = raw; // Uncompressed fallback (compSize == rawSize)
    }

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
    printf("Packed %u RDNA3 FP16 island shaders (%s): raw=%u B -> stored=%u B (%.2fx ratio)\n",
        hdr.count, compressed ? "LZNT1" : "RAW", hdr.rawSize, hdr.compSize, double(hdr.rawSize) / double(hdr.compSize));
    return 0;
}
