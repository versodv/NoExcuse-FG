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
// ntdll.dll native compression (built into Windows 8/10/11)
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
    uint32_t magic;      // 'R2SH' / 'R2I9' / 'R2S3'
    uint32_t count;
    uint32_t rawSize;
    uint32_t compSize;
};
#pragma pack(pop)

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        fprintf(stderr, "Usage: %s <rdna2_dxbc_dir> <island_dxbc_dir> <out_rdna2_shaders.bin> [--int8|--int8-static]\n", argv[0]);
        return 1;
    }
    std::string r2Dir = argv[1];
    std::string islDir = argv[2];
    std::string outPath = argv[3];
    int int8Mode = 0; // 0=FP16, 1=INT8 Dynamic, 2=INT8 Static
    for (int i = 4; i < argc; ++i) {
        if (strcmp(argv[i], "--int8") == 0) int8Mode = 1;
        else if (strcmp(argv[i], "--int8-static") == 0) int8Mode = 2;
        else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }
    if (!r2Dir.empty() && r2Dir.back() != '\\' && r2Dir.back() != '/') r2Dir.push_back('/');
    if (!islDir.empty() && islDir.back() != '\\' && islDir.back() != '/') islDir.push_back('/');

    static const int kWmmaPasses[] = {
        2,4,6,8,10,12,14,16,20,22,24,26,29,32,35,38,41,44,47,50,52,57,59,61,
        63,65,67,69,71,73,75,77,79,81,86,88,90,92,94,96,98,100,102,104,106,108,
        110,115,117,119,121,124,127,130,133,136,139,142,145,147,154,156,158,160,
        162,164,166,168,170,172,174,176,178,180,182,184,186,188
    };
    static const int kOddIslandPasses[] = {
        157,159,161,163,165,167,169,171,173,175,177,179,181,183,185
    };

    std::vector<PackEntry> entries;
    std::vector<uint8_t> payload;

    auto addFile = [&](int pn, const std::string& path) -> bool {
        std::ifstream f(path, std::ios::binary);
        if (!f) { fprintf(stderr, "Missing %s\n", path.c_str()); return false; }
        std::vector<uint8_t> d((std::istreambuf_iterator<char>(f)), {});
        if (d.empty()) { fprintf(stderr, "Empty shader file %s\n", path.c_str()); return false; }
        PackEntry e;
        e.passId = (uint32_t)pn;
        e.offset = (uint32_t)payload.size();
        e.size   = (uint32_t)d.size();
        entries.push_back(e);
        payload.insert(payload.end(), d.begin(), d.end());
        return true;
    };

    for (int pn : kWmmaPasses) {
        if (!addFile(pn, r2Dir + "mlfi_4k_pass" + std::to_string(pn) + "_rdna2.dxbc")) return 1;
    }
    for (int pn : kOddIslandPasses) {
        if (!addFile(pn, islDir + "mlfi_4k_pass" + std::to_string(pn) + "_fp16.dxbc")) return 1;
    }

    // Build raw blob: [entries array][payload bytes]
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
    hdr.magic    = (int8Mode == 2) ? 0x33533252u : ((int8Mode == 1) ? 0x39493252u : 0x48533252u); // 'R2S3', 'R2I9', or 'R2SH'
    hdr.count    = (uint32_t)entries.size();
    hdr.rawSize  = (uint32_t)raw.size();
    hdr.compSize = (uint32_t)comp.size();

    std::ofstream of(outPath, std::ios::binary);
    if (!of) {
        fprintf(stderr, "Failed to open output pack %s\n", outPath.c_str());
        return 1;
    }
    of.write((const char*)&hdr, sizeof(hdr));
    of.write((const char*)comp.data(), comp.size());
    if (!of.good()) {
        fprintf(stderr, "Failed to write output pack %s\n", outPath.c_str());
        return 1;
    }
    const char* tag = (int8Mode == 2) ? " INT8-STATIC" : ((int8Mode == 1) ? " INT8-DYN" : "");
    printf("Packed %u RDNA2%s shaders (%s): raw=%u B -> stored=%u B (%.2fx ratio)\n",
        hdr.count, tag, compressed ? "LZNT1" : "RAW", hdr.rawSize, hdr.compSize, double(hdr.rawSize) / double(hdr.compSize));
    return 0;
}
